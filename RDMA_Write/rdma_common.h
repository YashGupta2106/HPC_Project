#ifndef RDMA_COMMON_H
#define RDMA_COMMON_H

#include <iostream>
#include <vector>
#include <string>
#include <cstring>
#include <cstdint>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netdb.h>
#include <infiniband/verbs.h>
#include <byteswap.h>

// Constants
const int PORT = 12345;
// Increased to 64MB to accommodate Window Size 8 with large chunks (e.g. 8 * 4MB = 32MB)
const size_t RDMA_BUFFER_SIZE = 64 * 1024 * 1024; 
const int IB_PORT = 1;
// GID Index 1 is standard for IPv4 Soft-RoCE
const int GID_IDX = 1; 

#define DEBUG(x) std::cout << "[DEBUG] " << x << std::endl
#define ERROR(x) std::cerr << "[ERROR] " << x << std::endl

struct QPInfo {
    uint16_t lid;
    uint32_t qp_num;
    uint32_t psn;
    union ibv_gid gid;
} __attribute__((packed));

struct MRInfo {
    uint64_t addr;
    uint32_t rkey;
    uint32_t size;
} __attribute__((packed));

enum MsgType {
    MSG_CHUNK_READY,
    MSG_ACK,
    MSG_DONE
};

struct ControlMsg {
    MsgType type;
    uint64_t data_size;
    uint64_t offset; // ADDED: To tell server where in the buffer this chunk is
} __attribute__((packed));

static inline uint64_t htonll_u64(uint64_t v) {
    static const int num = 42;
    if (*(char *)&num == 42) return __bswap_64(v);
    return v;
}
static inline uint64_t ntohll_u64(uint64_t v) { return htonll_u64(v); }

static void sock_sync_write(int sockfd, const void* buf, size_t len) {
    const char* ptr = (const char*)buf;
    size_t remaining = len;
    while (remaining > 0) {
        ssize_t sent = write(sockfd, ptr, remaining);
        if (sent <= 0) { perror("write"); exit(1); }
        ptr += sent;
        remaining -= sent;
    }
}

static void sock_sync_read(int sockfd, void* buf, size_t len) {
    char* ptr = (char*)buf;
    size_t remaining = len;
    while (remaining > 0) {
        ssize_t received = read(sockfd, ptr, remaining);
        if (received <= 0) { perror("read"); exit(1); }
        ptr += received;
        remaining -= received;
    }
}

#endif // RDMA_COMMON_H