# rk3568_toolchain.cmake
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

# 1. 指定交叉编译器
# 通常你已经在系统中配置了环境变量，所以直接写名字即可。
# 如果提示找不到编译器，请将其替换为 SDK prebuilts 目录下的绝对路径。
set(CMAKE_C_COMPILER "/home/alientek/rk3568/sdk/linux/rk3568_linux_sdk/prebuilts/gcc/linux-x86/aarch64/gcc-buildroot-9.3.0-2020.03-x86_64_aarch64-rockchip-linux-gnu/bin/aarch64-linux-gcc")
set(CMAKE_CXX_COMPILER "/home/alientek/rk3568/sdk/linux/rk3568_linux_sdk/prebuilts/gcc/linux-x86/aarch64/gcc-buildroot-9.3.0-2020.03-x86_64_aarch64-rockchip-linux-gnu/bin/aarch64-linux-g++")

# 2. 指定极其重要的 Sysroot（系统根目录）
# CMake 会自动去这里寻找 V4L2 头文件、librockchip_mpp.so 等底层依赖
set(CMAKE_SYSROOT "/home/alientek/rk3568/sdk/linux/rk3568_linux_sdk/buildroot/output/rockchip_rk3568/host/aarch64-buildroot-linux-gnu/sysroot")

# 3. 限制 CMake 的搜索行为，防止它抓取到 PC (宿主机) 上的 x86 库
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
