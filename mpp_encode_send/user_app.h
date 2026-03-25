#ifndef _USER_APP_H
#define _USER_APP_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>   //（内存映射）
#include <fcntl.h>      //（文件控制）
#include <unistd.h>     //（Unix标准函数）
#include <sys/stat.h>   //（文件状态）
#include <errno.h>      //（错误号）
#include <semaphore.h>  //（信号量）

#include <iostream>
#include <queue>
#include <mutex>
#include <vector>
#include <atomic>
#include <condition_variable>

#include "camera.h"
#include "mpp_encode.h"
#include "netconn.h"

#define SHM_ENCODED "/shm_encoded"   //定义共享内存的名称
#define SEM_ENCODED "/sem_encoded"   //定义信号量的名称。

/*
 * UserApp 是项目的总调度类。
 * 它把三条链路串起来：
 * - Camera：负责采集原始 NV12 帧；
 * - RkEncoder：负责把原始帧压成 H.264；
 * - NetConn：负责把 H.264 通过 RTP/UDP 发出去。
 * 同时，UserApp 还负责：
 * - 用进程内队列把“编码线程”和“网络线程”解耦；
 * - 用共享内存 + 信号量把码流交给 record 进程落盘。
 */


class UserApp
{
    // -------------------- 图像与共享内存相关状态 --------------------
private:
    size_t m_frame_width;   //帧宽
    size_t m_frame_height;  //帧高
    size_t m_frame_size;   //帧大小
    size_t m_shm_size;  //共享内存的大小
    int shm_fd;       //共享内存对应的文件描述符
    sem_t *sem;       //指向信号量的指针
    void* shm_ptr;    //指向共享内存的指针

    // -------------------- 编码输入 / 输出缓冲区 --------------------
    void *m_encode_inbuf;    //送进编码器的输入帧
    uint8_t *m_encode_outbuf;  //编码器产出的码流
    uint8_t *m_encode_infobuf;    //额外信息区，可能放元数据/帧头/包信息
    Encode_Size_t m_encode_size;  //记录编码输出大小

    // -------------------- 线程、首帧信息与同步对象 --------------------
    pthread_t m_strmEnc_thread;     //编码线程的ID
    pthread_t m_netTrans_thread;    //网络传输线程的ID

    std::atomic<bool> is_first_frame;  //是否是第一帧，包含sps pps信息
    uint8_t *sps,*pps;     //：缓存 H.264 的 SPS/PPS 数据
    size_t sps_len, pps_len;  //对应长度

    std::queue<std::vector<uint8_t>> encoded_queue;
    pthread_mutex_t m_mutex; //互斥锁
    pthread_cond_t m_cond;   //条件变量



    // -------------------- 各功能模块对象 --------------------
private:
    int camera_fd;
    int net_trans_fd;

    Camera *camera;
    RkEncoder *rk_encoder;
    NetConn *net_trans;

public:
    // 构造时完成资源初始化，但真正开始采集/编码/发送要等 userAppStart()。
    UserApp(size_t camera_width, size_t camera_height,int fps, int fix_qp, MppFrameFormat raw_fmt);
    ~UserApp();  //析构函数，释放资源。

    int userAppStart();
    int streamEncode();
    int netTrans();

    static void* streamEncodeThread(void* pInstance);
    static void* netTransThread(void* pInstance);

};


#endif


