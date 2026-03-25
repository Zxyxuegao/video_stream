#ifndef _CAMERA_H_
#define _CAMERA_H_

#include <iostream>
#include <chrono>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/videodev2.h>
#include <cstring>

#include <fstream>
#include <vector>
#include <cerrno>
#include <linux/media.h>
#include <sys/stat.h>

#include <semaphore.h>
#include <sys/time.h>
#include <stdint.h>

#define VIDEO_DEVICE "/dev/video0"
#define WIDTH 3840
#define HEIGHT 2160
#define FRAME_SIZE (WIDTH * HEIGHT * 3 / 2)

/*
 * Camera 封装的是 Linux V4L2 多平面采集流程。
 * 使用顺序通常是：
 *   1. 构造函数：打开设备、设置格式、申请并映射缓冲区；
 *   2. startStreamOn()：通知驱动开始采集；
 *   3. getFramePtr()：取出一帧；
 *   4. flushFramePtr()：使用完毕后把缓冲区重新入队。
 */

// 准备缓冲区结构
/*
 * Buffer 对应驱动分配的一组 MMAP 缓冲区。
 * 对于多平面格式，一个缓冲区里可能包含多个 plane。
 */
struct Buffer 
{
    std::vector<void*> planes;//位置的地址
    std::vector<size_t> lengths;//长度
};
    
/*
 * 这里没有做图像格式转换，直接按摄像头输出的 NV12 原始数据往上层传。
 */
class Camera
{

    // 当前设备格式与缓冲区描述信息。
private:
    v4l2_format fmt;  //格式说明单”，用来记录画面尺寸和像素格式。
    std::vector<Buffer> buffers;//用来装多块摄像头数据。
    v4l2_buffer buf;
    v4l2_plane planes[VIDEO_MAX_PLANES];

public:
    // 打开的摄像头设备文件描述符。
    int m_video_fd;

public:
    Camera(size_t width, size_t height);
    ~Camera();

    int startStreamOn(void);//让摄像头开始工作。
    int getFramePtr(void* &frame_ptr,size_t &frame_size);//从摄像头取一帧数据。
    int flushFramePtr(void);// 重新入队缓冲区
};


#endif
