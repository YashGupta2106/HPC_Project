#include "common.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>

using namespace std;
using namespace std::chrono;

static int connect_to_server(const string& ip, int port) {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        perror("socket");
        return -1;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);

    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) <= 0) {
        perror("inet_pton");
        close(sock);
        return -1;
    }

    if (connect(sock, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("connect");
        close(sock);
        return -1;
    }

    return sock;
}

static double percentile(const vector<double>& data, double p) {
    if (data.empty()) return 0.0;
    if (data.size() == 1) return data[0];

    double idx = p * (data.size() - 1);
    size_t lo = static_cast<size_t>(floor(idx));
    size_t hi = static_cast<size_t>(ceil(idx));
    double w = idx - lo;

    double v_lo = data[lo];
    double v_hi = data[hi];
    return v_lo * (1.0 - w) + v_hi * w;
}

int main(int argc, char** argv) {
    if (argc < 7) {
        cerr << "Usage: " << argv[0]
             << " <target_ip> <port> <total_size_bytes> <chunk_size_bytes>"
             << " <window_size> <signal_ratio>" << endl;
        return 1;
    }

    BenchmarkParams params;
    params.target_ip   = argv[1];
    params.port        = stoi(argv[2]);
    params.total_size  = stoull(argv[3]);
    params.chunk_size  = stoull(argv[4]);
    params.window_size = stoi(argv[5]);
    params.signal_ratio = stoi(argv[6]);

    if (params.signal_ratio <= 0) params.signal_ratio = 1;
    if (params.chunk_size == 0) {
        cerr << "Chunk size must be > 0" << endl;
        return 1;
    }

    int sock = connect_to_server(params.target_ip, params.port);
    if (sock < 0) {
        return 1;
    }

    // Allocate and fill buffer
    vector<char> buffer(params.chunk_size);
    memset(buffer.data(), 'A', buffer.size());

    unsigned long long total_bytes = params.total_size;
    unsigned long long bytes_sent  = 0;

    vector<double> latencies_ms;
    // Rough upper bound for sample count
    unsigned long long num_chunks =
        (total_bytes + params.chunk_size - 1) / params.chunk_size;
    latencies_ms.reserve(static_cast<size_t>(num_chunks / params.signal_ratio + 10));

    auto t_start = steady_clock::now();

    unsigned long long chunk_index = 0;

    while (bytes_sent < total_bytes) {
        unsigned long long remaining = total_bytes - bytes_sent;
        size_t this_chunk = static_cast<size_t>(
            min(remaining, static_cast<unsigned long long>(params.chunk_size)));

        bool measure = (chunk_index % params.signal_ratio == 0);
        steady_clock::time_point t0, t1;

        if (measure) {
            t0 = steady_clock::now();
        }

        size_t sent_this_chunk = 0;
        while (sent_this_chunk < this_chunk) {
            ssize_t n = send(sock,
                             buffer.data() + sent_this_chunk,
                             this_chunk - sent_this_chunk,
                             0);
            if (n <= 0) {
                perror("send");
                close(sock);
                return 1;
            }
            sent_this_chunk += static_cast<size_t>(n);
        }

        if (measure) {
            t1 = steady_clock::now();
            double ms = duration_cast<microseconds>(t1 - t0).count() / 1000.0;
            latencies_ms.push_back(ms);
        }

        bytes_sent  += this_chunk;
        chunk_index++;
    }

    auto t_end = steady_clock::now();
    close(sock);

    double elapsed_sec = duration_cast<duration<double>>(t_end - t_start).count();
    double mb = static_cast<double>(total_bytes) / (1024.0 * 1024.0);
    double throughput_mbps = mb / elapsed_sec;

    sort(latencies_ms.begin(), latencies_ms.end());

    BenchmarkMetrics m;
    m.time_sec = elapsed_sec;
    m.throughput_mbps = throughput_mbps;
    m.p50_latency_ms = percentile(latencies_ms, 0.50);
    m.p90_latency_ms = percentile(latencies_ms, 0.90);
    m.p99_latency_ms = percentile(latencies_ms, 0.99);

    print_metrics_json(m);
    return 0;
}
