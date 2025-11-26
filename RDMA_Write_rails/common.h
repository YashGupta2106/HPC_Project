#ifndef COMMON_H
#define COMMON_H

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
#include <thread>
#include <chrono>
#include <atomic>

// Constants
#define TCP_PORT 12345
#define IB_PORT 1
#define CQ_DEPTH 128

// Structure to exchange QP information over TCP
struct QPInfo {
    uint16_t lid;
    uint32_t qp_num;
    uint32_t psn;
    uint32_t rkey;
    uint64_t addr;
    union ibv_gid gid; // For RoCE/Global routing
};

// Benchmark Metadata sent by Client to Server
struct BenchmarkMetadata {
    size_t total_size;
    size_t chunk_size;
    int window_size;
};

// Helper to die on error
static void die(const char *reason) {
    fprintf(stderr, "Error: %s. System Error: %s\n", reason, strerror(errno));
    exit(EXIT_FAILURE);
}

// Helper to get current time in seconds
static double get_time() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

#endif // COMMON_H
