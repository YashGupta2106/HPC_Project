#ifndef COMMON_H
#define COMMON_H

#include <cstdint>
#include <string>
#include <vector>
#include <iostream>
#include <algorithm>
#include <cmath>

// Default Parameters
#define DEFAULT_PORT 12345
#define DEFAULT_TOTAL_SIZE (1ULL * 1024 * 1024 * 1024) // 1GB
#define DEFAULT_CHUNK_SIZE (4 * 1024 * 1024)           // 4MB
#define DEFAULT_WINDOW 32
#define DEFAULT_SIGNAL 32

struct BenchmarkParams {
    std::string target_ip;
    uint64_t total_size;
    uint64_t chunk_size;
    int window_size;
    int signal_ratio;
    int concurrency; // Number of senders (clients)
};

struct BenchmarkMetrics {
    double throughput_mbps;
    double time_sec;
    double p50_latency_ms;
    double p90_latency_ms;
    double p99_latency_ms;
};

// Helper to print JSON
inline void print_metrics_json(const BenchmarkMetrics& m) {
    std::cout << "{"
              << "\"throughput_mbps\": " << m.throughput_mbps << ", "
              << "\"time_sec\": " << m.time_sec << ", "
              << "\"p50_latency_ms\": " << m.p50_latency_ms << ", "
              << "\"p90_latency_ms\": " << m.p90_latency_ms << ", "
              << "\"p99_latency_ms\": " << m.p99_latency_ms
              << "}" << std::endl;
}

#endif
