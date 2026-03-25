#include "user_app.h"

/*
 * main.cpp 只是项目入口：
 * 1. 创建 UserApp，总装摄像头、编码器和网络发送模块；
 * 2. 调用 userAppStart() 拉起工作线程；
 * 3. 主线程本身不参与业务处理，只负责保持进程存活。
 */

/*
 * 这里的分辨率、帧率、QP、像素格式是整个发送端的启动参数。
 * 如果后续要改采集规格或编码质量，通常从这里往下追。
 */
 
int main(void)
{
    UserApp user_app(3840,2160,30,28,MPP_FMT_YUV420SP);  //创建 UserApp 对象
    user_app.userAppStart();                            //启动整个应用
    while(true)
    {
        sleep(1);//主线程休眠，子线程继续运行
    }
    return 0;
}
