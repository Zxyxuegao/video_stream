#ifndef RK_ENCODER_H
#define RK_ENCODER_H

#include <bits/stdint-uintn.h>
#include <rk_mpi.h>
#include <rk_mpi_cmd.h>
#include <rk_type.h>
#include <mpp_buffer.h>
#include <mpp_frame.h>

/*
 * RkEncoder 是对 Rockchip MPP H.264 编码器的一层轻量封装。
 * 上层只需要关心三件事：
 * 1. init()：初始化编码器参数；
 * 2. encode()：输入一帧原始图，输出一帧码流；
 * 3. getExtraInfo()：从额外信息中拆出 SPS/PPS。
 */


/*
 * encode() 一次会返回两段长度：
 * - frame_data_len：本帧 H.264 码流长度；
 * - extra_info_len：编码器头信息长度，通常包含 SPS/PPS。
 */
typedef struct
{
    size_t frame_data_len;  //：编码后视频帧数据长度
    size_t extra_info_len;  //编码器输出的一些“额外信息”的长度（
}Encode_Size_t;

/*
 * 这组参数描述编码输入规格和编码策略。
 * 当前工程使用的是 NV12 + H.264 + 固定 QP。
 */
typedef struct
{
    MppFrameFormat fmt;
    int width;                    //宽度
    int height;                   //高
    int hor_stride;               //对齐后高度
    int ver_stride;               //
    int frame_size;               //
    int fps;                      //֡帧率
    int fix_qp;                   //
} Encoder_Param_t;

class RkEncoder
{
public:
    RkEncoder(Encoder_Param_t param);
    ~RkEncoder();

    int init();
    Encode_Size_t encode(void *inbuf, int insize, uint8_t* infobuf,uint8_t *outbuf);
    bool getExtraInfo(uint8_t* infobuf, size_t size, uint8_t** sps, size_t* sps_len,
                    uint8_t** pps, size_t* pps_len);

    int startCode3(uint8_t *buf);
    int startCode4(uint8_t *buf);

private:
    // MPP 编码器运行时句柄与中间对象。
    Encoder_Param_t m_param;
    MppCtx m_contex;   //编码器上下文
    MppApi *m_mpi;
    MppPacket m_packet = nullptr;
    MppFrame m_frame = nullptr;
    MppBuffer m_buffer = nullptr;
};

#endif
