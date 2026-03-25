#include "netconn.h"
#include <arpa/inet.h>
#include <unistd.h>
#include <cstring>
#include <sys/select.h>

using namespace std;

/*
 * 发送端默认走 UDP，因此这里只负责“尽量快地发送”。
 * 如果单个 NAL 太大，会拆成多个 RTP 包；可选的 ACK 重传逻辑目前默认关闭。
 */

namespace {
constexpr bool kEnableAck = false;
constexpr int kAckTimeoutMs = 200;
constexpr int kMaxRetries = 5;
}

/*
 * add_rtp_header() 只负责填写标准 12 字节 RTP 头，不处理业务负载。
 */
static int add_rtp_header(unsigned char *packet,
                          uint16_t seq,
                          uint32_t tstamp,
                          uint32_t ssrc,
                          int marker,
                          int payload_type)
{
    if (!packet) return 0;

    packet[0] = 0x80;
    packet[1] = static_cast<unsigned char>((marker ? 0x80 : 0x00) | (payload_type & 0x7F));
    packet[2] = static_cast<unsigned char>((seq >> 8) & 0xFF);
    packet[3] = static_cast<unsigned char>(seq & 0xFF);
    packet[4] = static_cast<unsigned char>((tstamp >> 24) & 0xFF);
    packet[5] = static_cast<unsigned char>((tstamp >> 16) & 0xFF);
    packet[6] = static_cast<unsigned char>((tstamp >> 8) & 0xFF);
    packet[7] = static_cast<unsigned char>(tstamp & 0xFF);
    packet[8] = static_cast<unsigned char>((ssrc >> 24) & 0xFF);
    packet[9] = static_cast<unsigned char>((ssrc >> 16) & 0xFF);
    packet[10] = static_cast<unsigned char>((ssrc >> 8) & 0xFF);
    packet[11] = static_cast<unsigned char>(ssrc & 0xFF);

    return RTP_HEADER_SIZE;
}

/*
 * 可选 ACK 接收函数：用于等待对端回 ACK。
 * 当前 kEnableAck = false，默认不会走到这个逻辑。
 */
static bool recv_ack_seq(int sockfd, uint16_t *ack_seq,
                         struct sockaddr_in *peer, socklen_t *peer_len,
                         int timeout_ms)
{
    if (!ack_seq || !peer || !peer_len) return false;

    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(sockfd, &readfds);

    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int ready = select(sockfd + 1, &readfds, nullptr, nullptr, &tv);
    if (ready <= 0) return false;

    uint16_t seq_net = 0;
    socklen_t len = *peer_len;
    ssize_t recv_len = recvfrom(sockfd, &seq_net, sizeof(seq_net), 0,
                                reinterpret_cast<struct sockaddr*>(peer), &len);
    if (recv_len != static_cast<ssize_t>(sizeof(seq_net))) return false;

    *peer_len = len;
    *ack_seq = ntohs(seq_net);
    return true;
}

NetConn::NetConn()
    : m_socketfd(-1),
      m_client_len(0),
      seq(0),
      tstamp(0),
      ssrc(6666),
      mutex_inited(false)
{
    memset(&m_client_addr, 0, sizeof(m_client_addr));
}

NetConn::~NetConn()
{
    if (m_socketfd >= 0) {
        close(m_socketfd);
        m_socketfd = -1;
    }
    if (mutex_inited) {
        pthread_mutex_destroy(&mutex);
        mutex_inited = false;
    }
}

/*
 * 初始化阶段会创建 UDP socket，并同时完成：
 * - 设置远端地址；
 * - 设置发送缓冲区；
 * - 绑定本地端口。
 */
int NetConn::netConnInit()
{
    if (pthread_mutex_init(&mutex, NULL) != 0) {
        cout << "net_trans mutex initialization failed" << endl;
        return -1;
    }
    mutex_inited = true;

    memset(&m_client_addr, 0, sizeof(m_client_addr));
    m_client_addr.sin_family = AF_INET;
    m_client_addr.sin_port = htons(8888);
    if (inet_pton(AF_INET, "192.168.137.91", &m_client_addr.sin_addr) != 1) {
        cerr << "Invalid client IP address" << endl;
        pthread_mutex_destroy(&mutex);
        mutex_inited = false;
        return -1;
    }
    m_client_len = sizeof(m_client_addr);

    seq = 0;
    tstamp = 0;

    m_socketfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (m_socketfd < 0) {
        cerr << "Failed to create UDP socket" << endl;
        pthread_mutex_destroy(&mutex);
        mutex_inited = false;
        return -1;
    }

    int sndbuf = 4 * 1024 * 1024;
    if (setsockopt(m_socketfd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf)) < 0) {
        cerr << "Failed to set SO_SNDBUF" << endl;
    }

    struct sockaddr_in local_addr;
    memset(&local_addr, 0, sizeof(local_addr));
    local_addr.sin_family = AF_INET;
    local_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    local_addr.sin_port = htons(PORT);
    if (bind(m_socketfd,
             reinterpret_cast<struct sockaddr*>(&local_addr),
             sizeof(local_addr)) < 0) {
        cerr << "Failed to bind UDP socket" << endl;
        close(m_socketfd);
        m_socketfd = -1;
        pthread_mutex_destroy(&mutex);
        mutex_inited = false;
        return -1;
    }

    return 0;
}

/*
 * waitConn() 通过先收一个包来学习对端地址。
 * 当前主流程没有主动调用它，远端地址是在 netConnInit() 里静态指定的。
 */
int NetConn::waitConn()
{
    socklen_t addr_len = sizeof(m_client_addr);
    char buffer[1];
    ssize_t recv_len = recvfrom(m_socketfd, buffer, sizeof(buffer), 0,
                                reinterpret_cast<struct sockaddr*>(&m_client_addr),
                                &addr_len);
    if (recv_len < 0) {
        cerr << "Failed to receive from UDP socket" << endl;
        return -1;
    }

    m_client_len = addr_len;
    cout << "Received connection from "
         << inet_ntoa(m_client_addr.sin_addr)
         << ":" << ntohs(m_client_addr.sin_port) << endl;

    return 0;
}

/*
 * 参数集（SPS/PPS）通常要在首帧前先发，
 * 否则接收端可能无法正确初始化解码器。
 */
int NetConn::udpSndParaSets(uint8_t* sps, size_t sps_len,
                            uint8_t* pps, size_t pps_len)
{
    if (!sps || !pps || sps_len == 0 || pps_len == 0) return -1;

    const int payload_type = 96;
    const int max_payload = MAX_UDP_PACKET_SIZE - RTP_HEADER_SIZE;
    if (max_payload <= 0) return -1;
    if (sps_len > static_cast<size_t>(max_payload) ||
        pps_len > static_cast<size_t>(max_payload)) {
        cerr << "SPS/PPS too large for a single RTP packet" << endl;
        return -1;
    }

    static uint8_t para_set_pack[MAX_UDP_PACKET_SIZE + RTP_HEADER_SIZE];

    pthread_mutex_lock(&mutex);

    memset(para_set_pack, 0, sizeof(para_set_pack));
    int packet_size = add_rtp_header(para_set_pack, seq++, tstamp, ssrc, 0, payload_type);
    if (packet_size == 0) {
        pthread_mutex_unlock(&mutex);
        return -1;
    }
    memcpy(para_set_pack + RTP_HEADER_SIZE, sps, sps_len);
    packet_size += static_cast<int>(sps_len);
    if (sendto(m_socketfd, para_set_pack, packet_size, 0,
               reinterpret_cast<struct sockaddr*>(&m_client_addr),
               sizeof(struct sockaddr_in)) <= 0) {
        cerr << "send sps failed" << endl;
        pthread_mutex_unlock(&mutex);
        return -1;
    }

    usleep(100);

    memset(para_set_pack, 0, sizeof(para_set_pack));
    packet_size = add_rtp_header(para_set_pack, seq++, tstamp, ssrc, 0, payload_type);
    if (packet_size == 0) {
        pthread_mutex_unlock(&mutex);
        return -1;
    }
    memcpy(para_set_pack + RTP_HEADER_SIZE, pps, pps_len);
    packet_size += static_cast<int>(pps_len);
    if (sendto(m_socketfd, para_set_pack, packet_size, 0,
               reinterpret_cast<struct sockaddr*>(&m_client_addr),
               sizeof(struct sockaddr_in)) <= 0) {
        cerr << "send pps failed" << endl;
        pthread_mutex_unlock(&mutex);
        return -1;
    }

    pthread_mutex_unlock(&mutex);
    return 0;
}

/*
 * udpSndStream() 负责发送一个完整 NAL。
 * 小包直接一个 RTP 发出；大包则自动走 FU-A 分片。
 */
int NetConn::udpSndStream(const char *nal_data, int nal_size,
                          int mark_end_of_frame)
{
    if (!nal_data || nal_size <= 0) return -1;

    static unsigned char packet[MAX_UDP_PACKET_SIZE + RTP_HEADER_SIZE];
    const int payload_type = 96;
    const int max_payload = MAX_UDP_PACKET_SIZE - RTP_HEADER_SIZE;
    if (max_payload <= 0) return -1;

    if (nal_size + RTP_HEADER_SIZE <= MAX_UDP_PACKET_SIZE) {
        pthread_mutex_lock(&mutex);

        int packet_size = add_rtp_header(packet, seq++, tstamp, ssrc,
                                         mark_end_of_frame, payload_type);
        if (packet_size == 0) {
            pthread_mutex_unlock(&mutex);
            return -1;
        }

        memcpy(packet + RTP_HEADER_SIZE, nal_data, nal_size);
        packet_size += nal_size;
        if (sendto(m_socketfd, packet, packet_size, 0,
                   reinterpret_cast<struct sockaddr*>(&m_client_addr),
                   sizeof(struct sockaddr_in)) <= 0) {
            cerr << "send failed" << endl;
            pthread_mutex_unlock(&mutex);
            return -1;
        }

        tstamp += 3000;
        pthread_mutex_unlock(&mutex);
        return 0;
    }

    const int nal_header_size = 1;
    if (nal_size <= nal_header_size) return -1;

    const int max_fu_payload = max_payload - 2;
    if (max_fu_payload <= 0) return -1;

    const unsigned char nal_header = static_cast<unsigned char>(nal_data[0]);
    const unsigned char nal_type = nal_header & 0x1F;
    const unsigned char nri = nal_header & 0x60;
    const unsigned char f_bit = nal_header & 0x80;
    const int fragments = (nal_size - nal_header_size + max_fu_payload - 1) / max_fu_payload;

    int remaining = nal_size - nal_header_size;
    const char *frag_ptr = nal_data + nal_header_size;
    bool is_first = true;

    pthread_mutex_lock(&mutex);

    for (int frag = 0; frag < fragments; ++frag) {
        const bool is_last = (frag == fragments - 1);
        const int payload_size = is_last ? remaining : max_fu_payload;

        const unsigned char fu_indicator = static_cast<unsigned char>(f_bit | nri | 28);
        const unsigned char fu_header = static_cast<unsigned char>((is_first ? 0x80 : 0x00) |
                                                                   (is_last ? 0x40 : 0x00) |
                                                                   nal_type);

        const uint16_t cur_seq = seq;
        int packet_size = add_rtp_header(packet, cur_seq, tstamp, ssrc,
                                         is_last ? mark_end_of_frame : 0,
                                         payload_type);
        if (packet_size == 0) {
            pthread_mutex_unlock(&mutex);
            return -1;
        }

        packet[RTP_HEADER_SIZE] = fu_indicator;
        packet[RTP_HEADER_SIZE + 1] = fu_header;
        memcpy(packet + RTP_HEADER_SIZE + 2, frag_ptr, payload_size);
        packet_size += payload_size + 2;

        bool sent_ok = false;
        const int retries = kEnableAck ? kMaxRetries : 1;
        for (int retry = 0; retry < retries; ++retry) {
            if (sendto(m_socketfd, packet, packet_size, 0,
                       reinterpret_cast<struct sockaddr*>(&m_client_addr),
                       sizeof(struct sockaddr_in)) <= 0) {
                cerr << "send failed" << endl;
                continue;
            }

            if (!kEnableAck) {
                sent_ok = true;
                break;
            }

            uint16_t ack_seq = 0;
            m_client_len = sizeof(m_client_addr);
            if (recv_ack_seq(m_socketfd, &ack_seq, &m_client_addr,
                             &m_client_len, kAckTimeoutMs) &&
                ack_seq == cur_seq) {
                sent_ok = true;
                break;
            }
        }

        if (!sent_ok) {
            cerr << "send fragment failed, seq=" << cur_seq << endl;
            pthread_mutex_unlock(&mutex);
            return -1;
        }

        frag_ptr += payload_size;
        remaining -= payload_size;
        is_first = false;
        ++seq;
        usleep(10);
    }

    tstamp += 3000;
    pthread_mutex_unlock(&mutex);
    return 0;
}
