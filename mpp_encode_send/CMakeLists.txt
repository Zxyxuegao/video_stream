cmake_minimum_required(VERSION 3.10)
project(VideoStreamingSystem)

# 设置 C++ 标准
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 寻找多线程库和 OpenCV 库
find_package(Threads REQUIRED)
find_package(OpenCV REQUIRED)

# ==========================================
# 1. 编译发送端：mpp_encode_send
# ==========================================
# 收集发送端的所有源文件 (根据你的新目录结构更新)
set(SEND_SRCS
    main.cpp
    user_app.cpp
    camera/camera.cpp
    mpp_encode/mpp_encode.cpp  # 目录名更新为 mpp_encode
    netconn/netconn.cpp

)

add_executable(mpp_encode_send ${SEND_SRCS})

# 包含头文件目录
target_include_directories(mpp_encode_send PRIVATE
    .                            # 包含顶层目录以便找到 user_app.h
    ./camera
    ./mpp_encode
    ./netconn
    
    ${OpenCV_INCLUDE_DIRS}
    "/home/alientek/rk3568/sdk/linux/rk3568_linux_sdk/external/mpp/osal/inc"
    "/home/alientek/rk3568/sdk/linux/rk3568_linux_sdk/buildroot/output/rockchip_rk3568/build/rockchip-mpp-develop/osal/inc"
    "/home/alientek/rk3568/sdk/linux/rk3568_linux_sdk/external/mpp/inc"
)

# 链接所需的动态库
target_link_libraries(mpp_encode_send PRIVATE 
    Threads::Threads 
    rockchip_mpp 
    ${OpenCV_LIBS}
    v4l2  
    avcodec
    avformat
    avutil
    swscale
)


