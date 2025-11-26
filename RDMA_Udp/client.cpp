#include "common.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#include <cmath>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using steady_clock = std::chrono::steady_clock;
using ns = std::chrono::nanoseconds;

int main(int argc, char** argv) {
    if (argc != 7) {
        std::cerr << "Usage: " << argv[0] << " <ip> <port> <size> <chunk> <window> <sig>\n";
        return 1;
    }

    const char* target_ip = argv[1];
    uint16_t port = (uint16_t)std::stoi(argv[2]);
    uint64_t total_size = std::stoull(argv[3]);
    uint32_t chunk_size = (uint32_t)std::stoul(argv[4]);
    uint32_t window_size = (uint32_t)std::stoul(argv[5]);
    uint32_t signaled_ratio = (uint32_t)std::stoul(argv[6]);

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return 1;

    sockaddr_in serv{};
    serv.sin_family = AF_INET;
    serv.sin_port = htons(port);
    inet_pton(AF_INET, target_ip, &serv.sin_addr);

    if (connect(sock, (sockaddr*)&serv, sizeof(serv)) < 0) {
        perror("connect");
        return 1;
    }

    Handshake hs{ total_size, chunk_size, window_size, signaled_ratio };
    send(sock, &hs, sizeof(hs), 0);

    std::vector<char> buffer(chunk_size);
    // Fill buffer to prevent zero-page optimization
    for (uint32_t i = 0; i < chunk_size; ++i) buffer[i] = (char)(i & 0xFF);

    uint64_t total_chunks = (total_size + chunk_size - 1) / chunk_size;
    std::vector<steady_clock::time_point> send_ts(total_chunks);
    std::vector<double> latencies_ms;
    latencies_ms.reserve(total_chunks);

    uint64_t next_chunk = 0;
    int64_t last_acked = -1; // FIXED: Signed integer
    uint64_t outstanding = 0;

    auto t0 = steady_clock::now();

    while ((uint64_t)(last_acked + 1) < total_chunks) {
        // Sending Loop
        while (outstanding < window_size && next_chunk < total_chunks) {
            uint64_t remain = total_size - next_chunk * (uint64_t)chunk_size;
            ssize_t to_send = std::min<uint64_t>(chunk_size, remain);

            send_ts[next_chunk] = steady_clock::now();
            ssize_t s = send(sock, buffer.data(), to_send, 0);
            if (s < 0) return 1;

            outstanding++;
            next_chunk++;
        }

        // Receiving Loop
        Ack ack;
        ssize_t r = recv(sock, &ack, sizeof(ack), 0);
        if (r == sizeof(ack)) {
            uint64_t server_last = ack.last_chunk_idx;
            if ((int64_t)server_last > last_acked) {
                auto now = steady_clock::now();
                for (int64_t idx = last_acked + 1; idx <= (int64_t)server_last; ++idx) {
                    double ms = std::chrono::duration_cast<ns>(now - send_ts[idx]).count() / 1e6;
                    latencies_ms.push_back(ms);
                    outstanding--;
                }
                last_acked = (int64_t)server_last;
            }
        } else if (r <= 0) {
            break;
        }
    }

    auto t1 = steady_clock::now();
    double time_sec = std::chrono::duration_cast<ns>(t1 - t0).count() / 1e9;
    double throughput_mbps = (double)total_size * 8.0 / 1e6 / time_sec; // Mbps

    if (latencies_ms.empty()) latencies_ms.push_back(0);
    std::sort(latencies_ms.begin(), latencies_ms.end());

    auto pct = [&](double p) {
        double idx = (p / 100.0) * (latencies_ms.size() - 1);
        size_t lo = (size_t)std::floor(idx);
        size_t hi = (size_t)std::ceil(idx);
        return latencies_ms[lo] * (hi - idx) + latencies_ms[hi] * (idx - lo);
    };

    std::cout << "{\"throughput_mbps\":" << throughput_mbps
              << ",\"time_sec\":" << time_sec
              << ",\"p50_latency_ms\":" << pct(50)
              << ",\"p90_latency_ms\":" << pct(90)
              << ",\"p99_latency_ms\":" << pct(99)
              << "}" << std::endl;

    close(sock);
    return 0;
}