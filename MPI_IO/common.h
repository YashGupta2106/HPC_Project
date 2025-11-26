#ifndef COMMON_H
#define COMMON_H

#include <iostream>
#include <string>
#include <vector>
#include <algorithm>
#include <chrono>
#include <cmath>

using namespace std;

struct BenchmarkParams {
    string target_ip;                // Server IP (for client)
    int    port;                     // Server port
    unsigned long long total_size;   // Total bytes to send
    unsigned long long chunk_size;   // Bytes per chunk
    int window_size;                 // In-flight ops (not heavily used for TCP)
    int signal_ratio;                // Measure latency every N-th chunk
};

struct BenchmarkMetrics {
    double throughput_mbps;
    double time_sec;
    double p50_latency_ms;
    double p90_latency_ms;
    double p99_latency_ms;
};

inline void print_metrics_json(const BenchmarkMetrics& m) {
    cout << "{"
         << "\"throughput_mbps\": " << m.throughput_mbps
         << ", \"time_sec\": " << m.time_sec
         << ", \"p50_latency_ms\": " << m.p50_latency_ms
         << ", \"p90_latency_ms\": " << m.p90_latency_ms
         << ", \"p99_latency_ms\": " << m.p99_latency_ms
         << "}" << endl;
}

#endif // COMMON_H
