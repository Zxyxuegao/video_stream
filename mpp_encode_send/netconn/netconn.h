#ifndef NET_CONN_H
#define NET_CONN_H

#include <iostream>
#include <cstdint>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define PORT 1155
#define MAX_UDP_PACKET_SIZE 1400
#define RTP_HEADER_SIZE 12

/*
 * NetConn 负责把 H.264 NAL 按 RTP over UDP 的形式发出去。
 * 功能包含：
 * - 初始化 UDP socket；
 * - 发送 SPS/PPS；
 * - 发送普通 NAL；
 * - 当单个 NAL 过大时，按 FU-A 方式分片。
 */

class NetConn
{
private:
    // 网络发送端维护的 socket、远端地址与 RTP 状态。
    int m_socketfd;
    struct sockaddr_in m_client_addr;
    socklen_t m_client_len;
    uint16_t seq;
    uint32_t tstamp;
    uint32_t ssrc;
    pthread_mutex_t mutex;
    bool mutex_inited;

public:
    NetConn();
    ~NetConn();
    int netConnInit();
    int waitConn();
    int udpSndParaSets(uint8_t* sps, size_t sps_len,
                       uint8_t* pps, size_t pps_len);
    int udpSndStream(const char *nal_data, int nal_size,
                     int mark_end_of_frame);
};

#endif
