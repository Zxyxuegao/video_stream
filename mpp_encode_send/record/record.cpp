#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <semaphore.h>
#include <iostream>
#include <fstream>
#include <ctime>
#include <iomanip>
#include <cstdint>

#include <iostream>

/*
 * record 是一个独立消费者进程。
 * 它不参与采集和编码，只做一件事：
 *   从共享内存读取编码端写入的 H.264 码流，并顺序写入文件。
 *
 * 共享内存布局约定为：
 *   [size_t 数据长度][实际 H.264 帧数据]
 */
#define VIDEO_FILENAME "./h264_video.h264"
#define SHM_ENCODED "/shm_encoded" 
#define SEM_ENCODED "/sem_encoded"

size_t width = 3840;
size_t height = 2160;

/*
 * record 进程启动后会：
 * 1. 打开共享内存；
 * 2. 打开命名信号量；
 * 3. 每次 sem_wait() 成功后读取一帧并写入文件。
 */
int main(void)
{
    int shm_fd = shm_open(SHM_ENCODED, O_RDONLY, 0);
    if(shm_fd < 0)
    {
        std::cerr << "shm fd open failed" << std::endl;
        exit(-1);
    }

    struct stat shm_stat;
    int ret = fstat(shm_fd,&shm_stat);
    if(ret != 0)
    {
        std::cerr << "get shm len failed" << std::endl;
        exit(-1);   
    }
    off_t shm_size = shm_stat.st_size;
    const void *shm_ptr = mmap(NULL, shm_size, PROT_READ, MAP_SHARED, shm_fd, 0);
    if(shm_ptr == MAP_FAILED)
    {
        std::cerr << "shm_ptr mmap failed" << std::endl;
        exit(-1);   
    }

    sem_t *sem = sem_open(SEM_ENCODED, 0);
    if (sem == SEM_FAILED) {
        perror("sem_open failed");
        return 1;
    }
    std::ofstream file(VIDEO_FILENAME,std::ios::binary);
    while(true)
    {
        if (sem_wait(sem) != 0) {
            std::cerr << "sem_wait failed: " << strerror(errno) << std::endl;
            break;
        }
        /* 将共享内存数据复制到VIDEO_FILENAME中*/
        size_t data_size = 0;
        memcpy(&data_size, shm_ptr, sizeof(size_t));
        if (data_size == 0) {
            std::cout << "Received exit signal" << std::endl;
            break;
        }       

        if (data_size > static_cast<size_t>(shm_size) - sizeof(size_t)) {
            std::cerr << "invalid frame size from shared memory: " << data_size << std::endl;
            break;
        }

        const uint8_t* frame_data = static_cast<const uint8_t*>(shm_ptr) + sizeof(size_t);
        file.write(reinterpret_cast<const char*>(frame_data), data_size);
        if (!file) {
            std::cerr << "Failed to write to file: " << VIDEO_FILENAME << std::endl;
            break;
        }
        file.flush();
    }

    file.close();
    sem_close(sem);
    munmap(const_cast<void*>(shm_ptr), shm_size);
    
    return 0;
}
