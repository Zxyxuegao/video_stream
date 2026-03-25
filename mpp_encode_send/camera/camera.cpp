#include "camera.h"

/*
 * 这个模块只关心“拿原始帧”，不关心编码和发送。
 * 上层通过 getFramePtr() 拿到驱动当前出队的缓冲区地址，
 * 处理完以后必须调用 flushFramePtr() 归还，否则驱动缓冲池会被耗尽。
 */

//这个模块的唯一任务，就是从 Linux 摄像头驱动里“拿到一帧原始图像”。
/*
    打开摄像头
    设置画面格式
    申请缓冲区
    开始采集
    取出一帧
    用完后把缓冲区还回去
*/

using namespace std;

static inline string fourcc_to_str(uint32_t fmt) 
{
    return string(reinterpret_cast<char*>(&fmt), 4);  //把数字当成4个字符读出来，拼成字符串返回。
}


/*
 * 构造函数完成标准 V4L2 初始化流程：
 * 打开设备 -> 设置格式 -> 申请缓冲区 -> mmap 到用户态 -> 全部入队待采集。
 */
Camera::Camera(size_t width, size_t height)
{
    // 打开视频设备
    m_video_fd = open(VIDEO_DEVICE, O_RDWR | O_NONBLOCK);//去系统里打开摄像头，拿到一个“把手
    if (m_video_fd < 0) 
        cout<<"camer open failed"<<endl;    

    // 设置格式 (多平面)
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;//这是多平面视频采集
    fmt.fmt.pix_mp.width = width;
    fmt.fmt.pix_mp.height = height;
    fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;//设置视频采集格式NV12。
    fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
    fmt.fmt.pix_mp.num_planes = 2;//告诉驱动：画面数据分成2块
    

    std::cout << "\n尝试设置格式: NV12 " << WIDTH << "x" << HEIGHT << std::endl;

    if (ioctl(m_video_fd, VIDIOC_S_FMT, &fmt) < 0) //请求驱动按这份规格设置画面,成功返回0
    {
        std::cerr << "设置格式失败: " << strerror(errno) << std::endl;
        
        // 尝试获取当前格式
        if (ioctl(m_video_fd, VIDIOC_G_FMT, &fmt) < 0)//尝试获取当前格式 。
        {
            perror("获取格式失败");
            close(m_video_fd);
            return ;
        }
        
        std::cout << "使用当前格式: " 
                  << fourcc_to_str(fmt.fmt.pix_mp.pixelformat)//NV12
                  << " " << fmt.fmt.pix_mp.width << "x" << fmt.fmt.pix_mp.height
                  << " 平面数: " << fmt.fmt.pix_mp.num_planes << std::endl;
    } else //格式返回成功
    {
        std::cout << "格式设置成功: " 
                  << fourcc_to_str(fmt.fmt.pix_mp.pixelformat)
                  << " " << fmt.fmt.pix_mp.width << "x" << fmt.fmt.pix_mp.height
                  << " 平面数: " << fmt.fmt.pix_mp.num_planes << std::endl;
    }
    
    // 请求缓冲区 (使用4个缓冲区提高可靠性)
    v4l2_requestbuffers req = {};                   //创建申请表并清零。
    req.count = 4;                                  //申请4个缓冲区
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;  //多平面采集类型。
    req.memory = V4L2_MEMORY_MMAP;                  //指定用内存映射方式
    
    if (ioctl(m_video_fd, VIDIOC_REQBUFS, &req) < 0)  //申请内存
    {
        perror("请求缓冲区失败");
        close(m_video_fd);
         
    }
    
    cout << "分配的缓冲区数量: " << req.count << endl;
    
    buffers.resize(req.count);
    
    // 查询并映射每个缓冲区
    for (unsigned int i = 0; i < req.count; i++) 
    {
        // v4l2_plane planes[VIDEO_MAX_PLANES] = {};
        // v4l2_buffer buf = {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        buf.length = fmt.fmt.pix_mp.num_planes;
        buf.m.planes = planes;
        
        if (ioctl(m_video_fd, VIDIOC_QUERYBUF, &buf) < 0)  //查询
        {
            perror(("查询缓冲区 " + to_string(i) + " 失败").c_str());
            close(m_video_fd);
        }
        
        // 映射每个平面
        for (unsigned int j = 0; j < buf.length; j++) //处理该缓冲区的每个平面。
        {
            std::cout << "缓冲区 " << i << " 平面 " << j 
                      << ": 长度=" << planes[j].length 
                      << ", 偏移=" << planes[j].m.mem_offset << std::endl;
            
            void* ptr = mmap(NULL, planes[j].length, PROT_READ | PROT_WRITE, 
                            MAP_SHARED, m_video_fd, planes[j].m.mem_offset);

            if (ptr == MAP_FAILED) 
            {
                perror(("映射缓冲区 " + std::to_string(i) + " 平面 " + std::to_string(j) + " 失败").c_str());
                close(m_video_fd);
                 
            }
            
            buffers[i].planes.push_back(ptr);
            buffers[i].lengths.push_back(planes[j].length);
        }
        
        // 将缓冲区加入队列
        if (ioctl(m_video_fd, VIDIOC_QBUF, &buf) < 0) 
        {
            perror(("缓冲区 " + std::to_string(i) + " 入队失败").c_str());
            close(m_video_fd);
        }
    }
}

/*
 * 当前析构函数只关闭设备。
 * 由于进程退出时内核也会回收映射区，这里没有逐个 munmap。
 */
Camera::~Camera()
{
    close(m_video_fd);
}


int Camera::startStreamOn() //让摄像头开始工作。
{
    // 开始捕获
    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(m_video_fd, VIDIOC_STREAMON, &type) < 0)   //VIDIOC_STREAMON开始采集数据到队列
    {
        perror("开始捕获失败");
        close(m_video_fd);
        return -1;
    }

    return 0;
}


/*
 * getFramePtr() 的输出不是“新申请的一块内存”，而是驱动缓冲区的地址。
 * 所以上层读取完数据后，一定要记得 flushFramePtr()。
 */
int Camera::getFramePtr(void* &frame_ptr,size_t &frame_size)//从摄像头取一帧数据。
{
    
    fd_set fds;
    FD_ZERO(&fds);    //先把 fds 清空。
    FD_SET( m_video_fd, &fds);   //把摄像头设备句柄 m_video_fd 加入到 fds 这个等待集合里。
    
    timeval tv = {1, 0};  // 1秒超时
    
    int r = select( m_video_fd + 1, &fds, NULL, NULL, &tv);
    if (r < 0) 
    {
        perror("select 错误");
        return -1;
    }
    
    // 准备缓冲区结构
    memset(planes,0,sizeof(v4l2_plane));
    memset(&buf,0,sizeof(v4l2_buffer));
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;  //处理的是“多平面视频采集缓冲区”。
    buf.memory = V4L2_MEMORY_MMAP;   //缓冲区的内存方式是 MMAP。
    buf.length = fmt.fmt.pix_mp.num_planes;    //这个缓冲区按2平面来描述。
    buf.m.planes = planes;    //把 planes 这块内存地址交给 buf
    
    // 从队列取出缓冲区
    if (ioctl( m_video_fd, VIDIOC_DQBUF, &buf) < 0) 
    {
        if (errno == EAGAIN) 
            return 1;  // 无数据，重试
        perror("取出缓冲区失败");
        return -1;
    }

    frame_ptr = buffers[buf.index].planes[0];//在驱动中，只用了一个平面，所以只需要读取planes[0]
    frame_size = buf.m.planes[0].bytesused;

    return 0;
}

/*
 * 归还缓冲区后，驱动才可以复用这块内存继续采集下一帧。
 */
int Camera::flushFramePtr(void)  //把刚才 getFramePtr() 取出来的那个缓冲区，再放回驱动队列里。
{
    // 重新入队缓冲区
    int ret = ioctl( m_video_fd, VIDIOC_QBUF, &buf);
    return ret;
}
