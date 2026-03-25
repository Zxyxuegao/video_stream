#include <iostream>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <linux/videodev2.h>
#include <unistd.h>
#include <memory.h>

#include <iomanip>
#include <chrono>

#include "mpp_encode.h"
#include "rk_mpi.h"
#include "rk_venc_ref.h"
#include "rk_venc_cfg.h"
#include "mpp_rc_api.h"
#include "mpp_env.h"
#include "rk_venc_cmd.h"

/*
 * 这一层把 Rockchip MPP 的底层调用收口成一个统一接口。
 * 关键步骤是：
 *   配置编码器参数 -> 提交原始帧 -> 取回编码包 -> 额外提取 SPS/PPS。
 */


#define MPP_ALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))  //内存对齐

/*
 * 构造函数主要根据像素格式推导单帧原始图大小。
 * 真正的 MPP 资源申请和参数下发在 init() 中完成。
 */
RkEncoder::RkEncoder(Encoder_Param_t param) :
    m_param(param)                              //成员初始化列表
{
    m_param.hor_stride = m_param.width;
    m_param.ver_stride = m_param.height;

    if (m_param.fmt == MPP_FMT_YUV420SP || m_param.fmt == MPP_FMT_YUV420P) {
    m_param.frame_size = m_param.hor_stride * m_param.ver_stride * 3 / 2;
    } else if (m_param.fmt == MPP_FMT_YUV422SP ||
            m_param.fmt == MPP_FMT_YUV422P ||
            m_param.fmt == MPP_FMT_YUV422SP_VU) {
        m_param.frame_size = m_param.hor_stride * m_param.ver_stride * 2;
    } else {
        m_param.frame_size = m_param.hor_stride * m_param.ver_stride * 4;
    }

    printf("frame_size = %d\n", m_param.frame_size);
}

RkEncoder::~RkEncoder()
{
    if (m_contex) {
        m_mpi->reset(m_contex);
        mpp_destroy(m_contex);
    }
}

/*
 * init() 负责创建并配置 H.264 编码器。
 * 这里固定了分辨率、帧率、QP、profile/level 等关键参数。
 */
int RkEncoder::init()
{
    MppEncCfg cfg;
    MppCodingType type = MPP_VIDEO_CodingAVC;
    int ret = 0;

    ret = mpp_create(&m_contex, &m_mpi);//向 MPP 申请并创建一个可用的编码器上下文和操作接口。
    if (ret) {
        printf("mpp create failed. error:%d", ret);
        return -1;
    }

    ret = mpp_init(m_contex, MPP_CTX_ENC, type);//初始化成一个 H.264 编码器上下文
    if (ret) {
        printf( "mpp init failed. error:%d", ret);
        return -1;
    }

    ret = mpp_enc_cfg_init(&cfg);        //初始化编码配置对象 cfg
    if (ret || !cfg) {
        printf( "mpp_enc_cfg_init failed error:%d", ret);
        return -1;
    }

    mpp_buffer_get(NULL, &m_buffer, m_param.frame_size); //向 MPP 申请一块 buffer，大小为 frame_size，保存到成员 m_buffer 

    /* 当前你板子上的 MPP 版本不支持这些 time_base / h264 时序项，先不要设置，避免启动时反复报 failed。 */

    /* fix input / output frame rate */                           //接下来固定输入/输出帧率配置（fps）
    mpp_enc_cfg_set_s32(cfg, "rc:fps_in_flex", 0);                //设置输入 fps “不可变
    mpp_enc_cfg_set_s32(cfg, "rc:fps_in_num", m_param.fps);       //设置输入 fps 分子为 m_param.fps
    mpp_enc_cfg_set_s32(cfg, "rc:fps_in_denorm", 1);              //设置输入 fps 分母为 1，所以输入帧率就是 fps/1
    mpp_enc_cfg_set_s32(cfg, "rc:fps_out_flex", 0);               //设置输出 fps 也固定不变
    mpp_enc_cfg_set_s32(cfg, "rc:fps_out_num", m_param.fps);      //输出 fps 分子同样设为 m_param.fps
    mpp_enc_cfg_set_s32(cfg, "rc:fps_out_denorm", 1);             //输出 fps 分母为 1


    /* setup bitrate for different rc_mode */                      //接下来设置码率（bps）相关参数。
    mpp_enc_cfg_set_s32(cfg, "rc:bps_target", 14400);              //设置目标码率为 14400 bps（约 14.4 kbps）

    mpp_enc_cfg_set_s32(cfg, "prep:width", m_param.width);         //设置输入宽度
    mpp_enc_cfg_set_s32(cfg, "prep:height", m_param.height);       //设置输入高度
    mpp_enc_cfg_set_s32(cfg, "prep:hor_stride", m_param.hor_stride);//设置输入水平 stride
    mpp_enc_cfg_set_s32(cfg, "prep:ver_stride", m_param.ver_stride);//设置输入垂直 stride。
    mpp_enc_cfg_set_s32(cfg, "prep:format", m_param.fmt);           //设置输入像素格式

    mpp_enc_cfg_set_s32(cfg, "rc:mode", MPP_ENC_RC_MODE_FIXQP);     //设置码率控制模式为 FIXQP：固定 QP
    mpp_enc_cfg_set_s32(cfg, "rc:qp_init", m_param.fix_qp);         //设置初始 QP
    mpp_enc_cfg_set_s32(cfg, "rc:qp_max", m_param.fix_qp);          //最大 QP = fix_qp（固定住）
    mpp_enc_cfg_set_s32(cfg, "rc:qp_min", m_param.fix_qp);          //最小 QP = fix_qp（固定住）
    mpp_enc_cfg_set_s32(cfg, "rc:qp_max_i", m_param.fix_qp);        //I 帧最大 QP 固定
    mpp_enc_cfg_set_s32(cfg, "rc:qp_min_i", m_param.fix_qp);        //I 帧最小 QP 固定
    mpp_enc_cfg_set_s32(cfg, "rc:qp_ip", 0);                        //设置 I/P 帧之间 QP 的偏移/差值。这里设 0 表示不偏移
    mpp_enc_cfg_set_s32(cfg, "rc:fqp_min_i", m_param.fix_qp);       //固定QP相关的 I 帧最小值。
    mpp_enc_cfg_set_s32(cfg, "rc:fqp_max_i", m_param.fix_qp);       //固定QP相关的 I 帧最大值。
    mpp_enc_cfg_set_s32(cfg, "rc:fqp_min_p", m_param.fix_qp);       //固定QP相关的 P 帧最小值
    mpp_enc_cfg_set_s32(cfg, "rc:fqp_max_p", m_param.fix_qp);       //固定QP相关的 P 帧最大值

    mpp_enc_cfg_set_s32(cfg, "h264:profile", 100);                  //设置 H.264 profile = 100（通常对应 High Profile）。
    /*
     * H.264 level_idc parameter
     * 10 / 11 / 12 / 13    - qcif@15fps / cif@7.5fps / cif@15fps / cif@30fps
     * 20 / 21 / 22         - cif@30fps / half-D1@@25fps / D1@12.5fps
     * 30 / 31 / 32         - D1@25fps / 720p@30fps / 720p@60fps
     * 40 / 41 / 42         - 1080p@30fps / 1080p@30fps / 1080p@60fps
     * 50 / 51 / 52         - 4K@30fps
     */
    mpp_enc_cfg_set_s32(cfg, "h264:level", 52);                         //设置 H.264 level 为 52（注释里对应 4K@30fps 级别能力）。
    mpp_enc_cfg_set_s32(cfg, "h264:cabac_en", 1);                       //开启 CABAC 熵编码
    mpp_enc_cfg_set_s32(cfg, "h264:cabac_idc", 0);                      //CABAC 相关的模式/等级参数
    mpp_enc_cfg_set_s32(cfg, "h264:trans8x8", 1);                       //允许 8x8 变换（High Profile 常用，提高压缩效率/画质）

    ret = m_mpi->control(m_contex, MPP_ENC_SET_CFG, cfg);   //control 命令把 cfg 应用到编码器上下文.前面 set 的所有参数在这里真正生效
    if (ret)                 //成功为0
    {
        printf( "mpi control MPP_ENC_SET_CFG failed error:%d", ret);
        mpp_enc_cfg_deinit(cfg);                        //失败了就释放 cfg 资源（编码配置对象销毁）。避免内存/资源泄漏
        return -1;
    }

    //关闭所有sei信息
    RK_U32 sei_mode = MPP_ENC_SEI_MODE_DISABLE;                             //定义一个 32 位无符号变量 sei_mode，默认值为“禁用 SEI”
    mpp_env_get_u32("sei_mode", &sei_mode, MPP_ENC_SEI_MODE_DISABLE);       //从环境变量读取 sei_mode
    ret = m_mpi->control(m_contex, MPP_ENC_SET_SEI_CFG, &sei_mode);         //把 SEI 配置下发到编码器
    if (ret)                                   //成功为0
    {
        printf( "mpi control close sei failed error:%d", ret);
        mpp_enc_cfg_deinit(cfg);              //释放 cfg
        return -1;
    }

    mpp_enc_cfg_deinit(cfg);    //“解码 cfg 的释放函数
    return ret;                 //成功是0
}

/*
 * encode() 每调用一次，就完成“一帧原始图 -> 一帧 H.264”的转换。
 * 其中 infobuf 保存编码头信息，outbuf 保存真正的视频帧数据。
 */
Encode_Size_t RkEncoder::encode(void *inbuf, int insize, uint8_t* infobuf,uint8_t *outbuf)//把一帧原始图像编码成 H.264，并把两类结果带出来
{
    int ret = 0;
    Encode_Size_t g_encode_size;
    

    ret = mpp_frame_init(&m_frame);
    if (ret) {
        printf( "mpp_frame_init failed\n");
    }

    mpp_frame_set_width(m_frame, m_param.width);            //设置帧宽度。
    mpp_frame_set_height(m_frame, m_param.height);          //设置帧高度。
    mpp_frame_set_hor_stride(m_frame, m_param.hor_stride);  //设置水平 stride。
    mpp_frame_set_ver_stride(m_frame, m_param.ver_stride);  //设置垂直 stride。
    mpp_frame_set_fmt(m_frame, m_param.fmt);                //设置帧的像素格式。
    mpp_frame_set_eos(m_frame, 0);                       //设置帧的结束标志（End Of Stream，EOS）。
    mpp_frame_set_buffer(m_frame, m_buffer);              //将之前分配的缓冲区与帧关联起来，以便存储帧数据。


    memcpy(mpp_buffer_get_ptr(m_buffer), inbuf, insize);    //将输入数据复制到帧的缓冲区中。
    ret = m_mpi->encode_put_frame(m_contex, m_frame);      //将准备好的帧提交给编码器进行编码处理。
    if (ret) {
        printf( "encoder put frame failed error:%d", ret);
    }
    //end = std::chrono::high_resolution_clock::now();
    //double put_ms = std::chrono::duration<double, std::milli>(end - start).count();
    //printf("  put耗时: %.3f ms", put_ms);

    //start = std::chrono::high_resolution_clock::now();
    ret = m_mpi->encode_get_packet(m_contex, &m_packet);   //从编码器获取编码后的数据包。
    if (ret) {
        printf( "encoder get packet failed error:%d", ret);
    }
    //end = std::chrono::high_resolution_clock::now();
    //double get_ms = std::chrono::duration<double, std::milli>(end - start).count();
    //printf("  get耗时: %.3f ms", get_ms);

    MppPacket m_extra_info = NULL;          //用于存储编码器输出的“额外信息”（如 SPS/PPS 数据）
    MppBuffer buffer = NULL;                //用于存储额外信息的缓冲区                
    size_t size = 1024;                     //假设额外信息不会超过 1KB  

    mpp_buffer_get(NULL, &buffer, size);                //申请一块大小为 size 的缓冲区，保存到 buffer 变量中。
    mpp_packet_init_with_buffer(&m_extra_info, buffer);//使用申请的缓冲区初始化一个 MppPacket，用于存储额外信息。
    mpp_packet_set_length(m_extra_info, 0);          //将额外信息包的长度初始化为 0。

    ret = m_mpi->control(m_contex, MPP_ENC_GET_HDR_SYNC, m_extra_info);
    if (ret) {
        printf( "mpi control enc get header sync failed");
        mpp_packet_deinit(&m_extra_info);         //释放额外信息包资源
        if (buffer)                        
            mpp_buffer_put(buffer);               //释  放缓冲区资源  
    }

    void *ptr_extra_info = mpp_packet_get_data(m_extra_info);    //获取额外信息包的数据指
    g_encode_size.extra_info_len = mpp_packet_get_length(m_extra_info);
    memcpy(infobuf, ptr_extra_info, g_encode_size.extra_info_len);

    mpp_packet_deinit(&m_extra_info);
    if (buffer)
        mpp_buffer_put(buffer);

    void *ptr_video_data = mpp_packet_get_data(m_packet);
    g_encode_size.frame_data_len = mpp_packet_get_length(m_packet);
    memcpy(outbuf, ptr_video_data, g_encode_size.frame_data_len);
    mpp_packet_deinit(&m_packet);

    return g_encode_size;   //`返回编码后的视频帧数据长度和额外信息长度
}

/*
 * 下面两个辅助函数用于判断 Annex-B 起始码长度。
 * 当前工程主要在解析 SPS/PPS 时会用到这类格式约定。
 */
int RkEncoder::startCode3(uint8_t *buf)
{
    if (buf[0] == 0 && buf[1] == 0 && buf[2] == 1)
        return 1;
    else
        return 0;
}

int RkEncoder::startCode4(uint8_t *buf)
{
    if (buf[0] == 0 && buf[1] == 0 && buf[2] == 0 && buf[3] == 1)
        return 1;
    else
        return 0;
}



/*
 * getExtraInfo() 从编码器返回的额外信息里拆出 SPS/PPS。
 * 上层会在首帧发送前，把这两段参数集先单独发给接收端。
 */
bool RkEncoder::getExtraInfo(uint8_t* infobuf, size_t size, 
                    uint8_t** sps, size_t* sps_len,
                    uint8_t** pps, size_t* pps_len)
{
    // 1. 安全检查：如果数据太短，或者指针为空，直接返回失败
    if (!infobuf || size < 8) return false;

    // 起始码长度 (00 00 00 01)
    const size_t start_code_len = 4;
    // 假设 SPS 从第 4 个字节开始（跳过开头的第一个起始码）
    size_t sps_start_idx = 4;
    
    // 2. 寻找中间的分隔符 (PPS 的起始码)
    // 这里的 i <= size - start_code_len 是防止越界的关键！
    size_t pps_start_idx = 0;
    bool found_pps = false;

    for (size_t i = sps_start_idx; i <= size - start_code_len; i++)
    {
        // 检查是否是 00 00 00 01
        if (infobuf[i] == 0x00 && infobuf[i+1] == 0x00 && 
            infobuf[i+2] == 0x00 && infobuf[i+3] == 0x01)
        {
            pps_start_idx = i;
            found_pps = true;
            break; 
        }
    }

    // 3. 如果跑完整个数据都没找到 PPS，说明数据坏了，返回失败
    if (!found_pps) {
        printf("Error: Can not find PPS start code!\n");
        return false;
    }

    // 4. 计算长度并拷贝 SPS
    *sps_len = pps_start_idx - sps_start_idx;
    
    // 申请内存
    *sps = (uint8_t*)malloc(*sps_len);
    if (*sps == nullptr) return false; // 如果内存不够了，防崩溃
    
    memcpy(*sps, infobuf + sps_start_idx, *sps_len);

    // 5. 计算长度并拷贝 PPS
    // PPS 数据在 start code 之后，所以要 +4 跳过那个 00 00 00 01
    size_t pps_data_idx = pps_start_idx + start_code_len;
    *pps_len = size - pps_data_idx;
    
    // 再次检查长度是否合法
    if (*pps_len <= 0) { 
         free(*sps); // 失败时要把刚才申请的 SPS 释放掉，防止泄漏！
         return false; 
    }

    *pps = (uint8_t*)malloc(*pps_len);
    if (*pps == nullptr) {
        free(*sps); // 同上，失败了要清理垃圾
        return false;
    }
    memcpy(*pps, infobuf + pps_data_idx, *pps_len);

    return true;
}
