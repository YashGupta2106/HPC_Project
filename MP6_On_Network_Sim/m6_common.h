#ifndef M6_COMMON_H
#define M6_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <infiniband/verbs.h>
#include <vector>
#include <iostream>

// Constants
#define TCP_PORT 12345
#define IB_PORT 1
#define CQ_DEPTH 100
#define MAX_CHUNK_SIZE (1024 * 1024) // 1MB chunk size
#define MAX_RAILS 1

// Structure to exchange QP information over TCP
struct QPInfo {
    uint16_t lid;
    uint32_t qp_num;
    uint32_t psn;
    uint32_t rkey;
    uint64_t addr;
    union ibv_gid gid; // For RoCE/Global routing
};

// Metadata sent before the actual data
struct FileMetadata {
    size_t original_size;
    size_t compressed_size;
    int num_chunks;
    char filename[256];
};

// Helper to die on error
static void die(const char *reason) {
    fprintf(stderr, "%s\n", reason);
    exit(EXIT_FAILURE);
}

// Helper to get current time in seconds
static double get_time() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

#endif // M6_COMMON_H
