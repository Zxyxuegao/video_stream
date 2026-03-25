#include "user_app.h"

using namespace std;

/*
 * 这个文件是整个工程的核心调度层。
 * 数据流向可以概括成：
 *   Camera -> RkEncoder -> { encoded_queue -> NetConn }
 *                        -> { shared memory -> record 进程 }
 *
 * 也就是说，一帧原始图像会在这里被分发成两条消费链路：
 * 一条实时发送给远端，一条本地保存到共享内存，供录像进程读取。
 */

/* 
        第一，在构造函数里把整个发送端系统搭起来：初始化网络模块、创建摄像头对象、分配编码输入输出缓冲、初始化 Rockchip MPP 编码器、再准备共享内存和信号量。
        第二，在 userAppStart() 里创建两个线程：一个专门做采集+编码，一个专门做网络发送。
        第三，编码线程把每一帧压成 H.264 后，一份塞进进程内队列给网络线程，一份写进共享内存给“录像进程”之类的别的消费者。网络线程则从队列里取帧，把 SPS/PPS 和后续视频流发出去。
        所以你可以先把这份文件在脑子里简化成：
        构造阶段：准备资源
        编码线程：camera -> encoder -> queue/shm
        发送线程：queue -> udp send


        初始化资源 → 开线程 → 采集编码 → 入队/共享内存 → 网络发送。
        
 */



/*
 * 构造函数阶段只做“系统搭建”，不做实际的采集和发送。
 * 这里会依次准备：网络、摄像头、编码器、线程同步对象、IPC 资源。
 */
UserApp::UserApp(size_t camera_width, size_t camera_height,int fps, int fix_qp, MppFrameFormat raw_fmt)
: m_frame_width(camera_width),m_frame_height(camera_height)
{
    /* 创建网络传输对象并初始化*/
    net_trans = new NetConn();
    if (net_trans->netConnInit() != 0) {
        cerr << "net init failed" << endl;
        exit(-1);
    }

    /* 创建camera对象*/
    camera = new Camera(camera_width,camera_height);
    cout<<"创建camera对象成功"<<endl;

    if(raw_fmt == MPP_FMT_YUV420SP)
        m_frame_size = camera_width * camera_height * 3 / 2;
    else   
        cerr<<"invalid raw format"<<endl;

    Encoder_Param_t param;    //把分辨率、fps、fix_qp、stride、frame_size 都填好，交给编码器用。
    param.fmt = raw_fmt;
    param.width = camera_width;
    param.height = camera_height;
    param.fps = fps;
    param.fix_qp = fix_qp;
    // 计算帧大小和步长
    param.hor_stride = camera_width;
    param.ver_stride = camera_height;
    param.frame_size = m_frame_size; // NV12单帧大小

    /* 分配各缓冲区*/
    m_encode_inbuf = (uint8_t*)malloc(param.frame_size); //放一帧 NV12 原始图
    m_encode_outbuf = (uint8_t*)malloc(param.frame_size * 2); // 输出缓冲区稍大些，放编码后的 H264 码流
    m_encode_infobuf = (uint8_t*)malloc(param.frame_size); //放 MPP 取到的“extra info”（通常是 SPS/PPS 等头信息）
    if (!m_encode_inbuf || !m_encode_outbuf || !m_encode_infobuf) 
    {
        printf("malloc buffer failed\n");
        free(m_encode_inbuf);
        free(m_encode_infobuf);
        free(m_encode_outbuf);
    }

    /* 创建编码器对象*/
    rk_encoder = new RkEncoder(param);
    if(rk_encoder->init() != 0) 
        cerr<<"encoder init failed"<<endl;
    cout<<"创建编码器对象成功"<<endl;

    /* 变量初始化*/
    m_shm_size = sizeof(size_t) + m_frame_size * 2;
    is_first_frame.store(true);
    sps = nullptr;
    pps = nullptr;
    sps_len = 0;
    pps_len = 0;
    
    pthread_mutex_init(&m_mutex,NULL);
    pthread_cond_init(&m_cond,NULL);

    /* IPC相关 共享内存 信号量*/
    shm_fd = shm_open(SHM_ENCODED, O_CREAT | O_RDWR, 0666);
    if(shm_fd < 0)
    {
        cerr << "create shm fd failse" << endl;
        exit(-1);
    }  

    int ret = ftruncate(shm_fd, m_shm_size);    //设置共享内存大小
    if(ret != 0)
    {
        cerr << "shm memery set failed " << endl;
        exit(-1);
    } 

    shm_ptr = mmap(NULL, m_shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if(shm_ptr == MAP_FAILED)
    {
        cerr << "shm_ptr mmap failed" << endl;
        exit(-1);
    }

    sem = sem_open(SEM_ENCODED, O_CREAT, 0666, 0);
    if (sem == SEM_FAILED) {
        perror("sem_open failed");
        munmap(shm_ptr, m_shm_size);
        exit(-1);
    }

}
/*
 * userAppStart() 负责启动两个后台线程：
 * 1. 编码线程：采集 + 编码 + 分发；
 * 2. 发送线程：从队列取出码流并通过 RTP/UDP 发送。
 */
/* 创建线程*/
int UserApp::userAppStart()
{
    int ret = 0;
    ret = pthread_create(&m_netTrans_thread, NULL,netTransThread, static_cast<void*>(this));       //发送线程
    if (ret != 0) {
       cerr << "Failed to create net transfer thread."<<endl;
       return -1;
    }
    pthread_detach(m_netTrans_thread);              //分离线程

    ret = pthread_create(&m_strmEnc_thread, NULL,streamEncodeThread,  static_cast<void*>(this));    //编码线程
    if (ret != 0) {
        cerr << "Failed to create net transfer thread."<<endl;
        return -1;
    }
    pthread_detach(m_strmEnc_thread);                //分离线程
    return ret;
}


/*
 * streamEncode() 是生产者线程。
 * 它持续从摄像头拿一帧 NV12，编码成 H.264，然后把结果同时投递到：
 * - encoded_queue：给网络线程发送；
 * - 共享内存：给 record 进程保存。
 */
int UserApp::streamEncode()          //不断从摄像头取原始视频帧，交给编码器压成 H.264，然后把结果分发出去
{
    size_t enc_frame = 0;            // 计数器：记录这是第几帧画面
    camera->startStreamOn();         // 打开摄像头，告诉驱动“我要开始录像了”
    cout<<"stream encode"<<endl;

    while(true)
    {
        // --- 1. 抓取原始数据 ---
        auto start = chrono::high_resolution_clock::now();    // 掐一下秒表，记下开始时间
        // 从摄像头获取一帧原始画面（YUV格式）。
        // m_encode_inbuf 是空盘子，m_frame_size 是画面大小。
        camera->getFramePtr(m_encode_inbuf,m_frame_size);
        // --- 2. H.264 编码 (压缩) ---
        // 调用 RK 的硬件编码器，把巨大的 YUV 原始数据压缩成小巧的 H.264 数据。
        // 输入是 inbuf，输出放在 m_encode_outbuf 。
        m_encode_size = rk_encoder->encode(m_encode_inbuf,m_frame_size,
                                m_encode_infobuf,m_encode_outbuf);
        // 如果编码出来的数据长度 <= 0，说明失败了，跳过这次循环，重做。
        if (m_encode_size.frame_data_len <= 0) 
        {
            printf("encode frame %ld failed\n", enc_frame);
            continue;
        }
        // --- 3. 计算耗时 (性能分析) ---
        // 这一段纯粹是为了打印日志，看看处理这一帧花了多少毫秒。
        auto end = chrono::high_resolution_clock::now();
        double encode_ms = chrono::duration<double, milli>(end - start).count();
        auto ms_since_epoch = chrono::duration_cast<chrono::milliseconds>
            (start.time_since_epoch()).count();
        printf("开始编码: %ld  编码耗时: %.3f ms", ms_since_epoch,encode_ms);

        // --- 4. 处理第一帧的关键信息 (SPS/PPS) ---
        // 视频流的第一帧非常特殊，必须包含“说明书”（分辨率是多少、怎么解码等），这叫 SPS/PPS。
        if(is_first_frame.load(memory_order_acquire))     // 如果是第一帧
        {
            // 从编码器里把“说明书”(SPS/PPS) 提取出来
            bool sta =rk_encoder->getExtraInfo(m_encode_infobuf,
                            m_encode_size.extra_info_len,
                            &sps, &sps_len, &pps, &pps_len);
            if(sta == false) 
                cerr<<"read sps pps failed"<<endl;
            // 录制进程应先启动，编码端无需阻塞等待信号。
        }
        // --- 5. 归还缓冲区 ---
        // 告诉摄像头：“这一帧我用完了，把内存还给你，你可以去拍下一张了”。
        // 如果不还，摄像头的缓冲区满了就不工作了。
        camera->flushFramePtr();
        enc_frame++;
        cout<<" 编码帧 "<<enc_frame<<endl;

        /* 将m_encode_outbuf放入encoded_queue中*/
        // --- 6. 【关键】放入发送队列 (给网络线程) ---
        // 把编码好的数据 (m_encode_outbuf) 复制到一个 vector (动态数组) 里。
        vector<uint8_t> encoded_frame(m_encode_outbuf,
                            m_encode_outbuf + m_encode_size.frame_data_len);
        pthread_mutex_lock(&m_mutex);
        encoded_queue.push(move(encoded_frame));    // 把数据推入队列
        pthread_cond_signal(&m_cond);
        pthread_mutex_unlock(&m_mutex);
        /* 将m_encode_outbuf放入共享内存中*/
        // --- 7. 放入共享内存 (给录像进程) ---
        // 这里是为了进程间通信（IPC）。你不仅要发网络，还要把数据给本地的录像程序。
        // 先拷贝数据长度，再拷贝具体数据到 shm_ptr (共享内存地址)。
        memcpy(shm_ptr,&m_encode_size.frame_data_len,sizeof(size_t));
        memcpy(static_cast<uint8_t*>(shm_ptr) + sizeof(size_t),
               m_encode_outbuf, m_encode_size.frame_data_len);//指针偏移
        sem_post(sem);      // 通知消费者
        usleep(20*1000); 
    }
    return 0;
}

/*
 * netTrans() 是消费者线程。
 * 它从 encoded_queue 中取出编码后的 H.264 帧，
 * 首帧先补发 SPS/PPS，后续再按 RTP 规则发送实际视频 NAL。
 */
int UserApp::netTrans()
{
    size_t snd_frame = 0;           // 发送帧计数器
    uint8_t offset = 0;             // 偏移量：用来跳过不需要的数据头
    while(true)
    {
        /* 从encoded_queue队列中取出一帧数据*/
        // --- 1. 从队列取数据 ---
        vector<uint8_t> encoded_frame;     // 准备一个袋子装数据
        pthread_mutex_lock(&m_mutex);
        while(encoded_queue.empty())
            pthread_cond_wait(&m_cond,&m_mutex);   // 如果空的就等待
        // 把队列最前面的数据取出来，放到 encoded_frame 里
        encoded_frame = move(encoded_queue.front());
        encoded_queue.pop();                    // 把队列里那个删掉
        pthread_mutex_unlock(&m_mutex);
        // --- 2. 发送 SPS/PPS (如果是第一帧) ---
        if(is_first_frame.load(memory_order_acquire))
        {
            if(sps != nullptr && pps != nullptr)
            {
                // 先通过 UDP 把“说明书” (SPS/PPS) 发给接收端。
                // 如果不发这个，VLC 或播放器就不知道怎么解码，画面是黑的或者花的。
                net_trans->udpSndParaSets(sps,sps_len,pps,pps_len);
                // 计算偏移量：
                // 第一帧数据里通常混杂了 SPS/PPS 和图像数据。
                // 既然刚才我们单独发了 SPS/PPS，那发送图像时就要把这部分跳过。
                // 12 可能是你自己定义的头部长度或者 NAL Header 的长度。
                offset = sps_len + pps_len + 12;    //12 包含了sps、pps、第一帧数据的nal head
            }
            // 标记：第一帧处理完了，下次就是普通帧了。
            is_first_frame.store(false,std::memory_order_release);
        }
        else 
            offset = 4;    // 普通帧通常跳过 4 字节的 Start Code (00 00 00 01)
        // --- 3. 发送视频数据 ---
        auto start = chrono::high_resolution_clock::now();
        // 调用 UDP 发送函数。
        // 指针偏移 offset，只发纯视频数据。
        // 第三个参数 '1' 可能代表这是一个关键帧(I帧)或者是分包的标志，具体看 netconn 实现。
        int ret = net_trans->udpSndStream(reinterpret_cast<char*>(encoded_frame.data()) + offset,
                        static_cast<int>(encoded_frame.size() - offset), 1);
        if (ret != 0)
        {
            printf("send frame %ld failed\n", snd_frame);
            continue;
        }
        // --- 4. 打印日志与流控 ---
        auto end = chrono::high_resolution_clock::now();
        double encode_ms = std::chrono::duration<double, std::milli>(end - start).count();
        auto ms_since_epoch = std::chrono::duration_cast<std::chrono::milliseconds>
            (start.time_since_epoch()).count();
        printf("开始发送: %ld  发送耗时: %.3f ms", ms_since_epoch,encode_ms);
        snd_frame++;
        cout<<" 发送帧 "<<snd_frame<<endl;
        // 强制休眠 33ms。
        // 1000ms / 33ms ≈ 30 FPS。
        // 这里是为了限制发送速度，防止发太快把网络堵死，或者接收端处理不过来。
        usleep(33*1000);//帧率控制
    }
    return 0;
}



/*
 * pthread 只能接受普通函数指针，
 * 所以这里用两个静态包装函数把调用转发到类成员函数。
 */
void* UserApp::netTransThread(void* pIntance)
{
    UserApp* instance = reinterpret_cast<UserApp*>(pIntance);
    instance->netTrans();
    return nullptr;
}

void* UserApp::streamEncodeThread(void* pInstance)
{
    UserApp* instance = reinterpret_cast<UserApp*>(pInstance);
    instance->streamEncode(); 
    return nullptr;
}

/*
 * 析构函数按“谁申请谁释放”的原则回收全部资源。
 * 注意这里既包含进程内资源，也包含 IPC 资源（sem / shm）。
 */
//析构函数
UserApp::~UserApp()
{
    free(m_encode_inbuf);
    free(m_encode_outbuf);
    free(m_encode_infobuf);
    if (sps) free(sps);
    if (pps) free(pps);
    delete(rk_encoder);
    delete(camera);
    delete(net_trans);
    if (sem && sem != SEM_FAILED) sem_close(sem);
    if (shm_ptr && shm_ptr != MAP_FAILED) munmap(shm_ptr, m_shm_size);
    if (shm_fd >= 0) close(shm_fd);
}


