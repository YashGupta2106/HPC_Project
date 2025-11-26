#include <mpi.h>
#include <iostream>
#include <vector>
#include <cstring>
#include <algorithm>
#include <numeric>
#include "common.h" // Assumes common.h is in the same directory or include path

using namespace std;

// --- Server (Rank 0) ---
void run_server(uint64_t total_size) {
    // Allocate memory window using MPI_Alloc_mem for better RMA support
    char* buffer;
    MPI_Alloc_mem(total_size, MPI_INFO_NULL, &buffer);
    memset(buffer, 0, total_size);

    MPI_Win win;
    MPI_Win_create(buffer, total_size, 1, MPI_INFO_NULL, MPI_COMM_WORLD, &win);

    // Passive Target Synchronization (Lock/Unlock)
    // We use a Start Barrier to align start times.
    // We replace the End Barrier with a Recv loop to ensure Rank 0 is "alive" 
    // and making progress (processing RMA requests) while waiting for clients.
    
    MPI_Barrier(MPI_COMM_WORLD); // Sync Start

    // Wait for all clients to finish
    int nprocs;
    MPI_Comm_size(MPI_COMM_WORLD, &nprocs);
    for (int i = 1; i < nprocs; i++) {
        int dummy;
        MPI_Status st;
        MPI_Recv(&dummy, 1, MPI_INT, i, 999, MPI_COMM_WORLD, &st);
    }

    MPI_Win_free(&win);
    MPI_Free_mem(buffer);
}

// --- Client (Rank > 0) ---
void run_client(int rank, const BenchmarkParams& params) {
    // Allocate local buffer
    char* buffer = new char[params.chunk_size];
    memset(buffer, 'A' + rank, params.chunk_size);

    // Connect to Server (Rank 0) via Window
    MPI_Win win;
    // Clients must also call create, but with size 0.
    MPI_Win_create(NULL, 0, 1, MPI_INFO_NULL, MPI_COMM_WORLD, &win);

    MPI_Barrier(MPI_COMM_WORLD); // Sync Start (Aligns with Server)

    // Start Passive Epoch
    MPI_Win_lock(MPI_LOCK_SHARED, 0, 0, win); 

    double start_time = MPI_Wtime();

    uint64_t bytes_sent = 0;
    int ops_in_flight = 0;
    std::vector<double> latencies;
    latencies.reserve(params.total_size / params.chunk_size + 100);

    // Loop
    while (bytes_sent < params.total_size) {
        uint64_t this_chunk = std::min(params.chunk_size, params.total_size - bytes_sent);
        
        double t_op_start = MPI_Wtime();
        
        MPI_Put(buffer, this_chunk, MPI_BYTE, 0, bytes_sent, this_chunk, MPI_BYTE, win);
        
        ops_in_flight++;
        
        // Signaling / Flushing Logic
        bool signal = (ops_in_flight % params.signal_ratio == 0);
        bool flush = (ops_in_flight >= params.window_size);

        if (signal || flush) {
            MPI_Win_flush(0, win);
            ops_in_flight = 0;
        }

        double t_op_end = MPI_Wtime();
        latencies.push_back((t_op_end - t_op_start) * 1000.0); // ms

        bytes_sent += this_chunk;
    }
    
    // Final Flush
    MPI_Win_flush(0, win);
    MPI_Win_unlock(0, win);

    // Signal Server that we are done
    int dummy = 0;
    MPI_Send(&dummy, 1, MPI_INT, 0, 999, MPI_COMM_WORLD);

    double end_time = MPI_Wtime();
    double total_time = end_time - start_time;

    // Calculate Metrics
    BenchmarkMetrics m;
    m.time_sec = total_time;
    m.throughput_mbps = (double)params.total_size / (1024.0 * 1024.0) / total_time;
    
    std::sort(latencies.begin(), latencies.end());
    m.p50_latency_ms = latencies[latencies.size() * 0.50];
    m.p90_latency_ms = latencies[latencies.size() * 0.90];
    m.p99_latency_ms = latencies[latencies.size() * 0.99];

    // Only print if we are the "primary" client or print all?
    // "Client... must print a single line of JSON".
    // If we have multiple clients, we get multiple JSONs. The script should handle this.
    print_metrics_json(m);

    MPI_Win_free(&win);
    delete[] buffer;
}

int main(int argc, char** argv) {
    MPI_Init(&argc, &argv);

    int rank, nprocs;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &nprocs);

    // Parse Args
    // Usage: ./binary <target_ip> <total_size> <chunk_size> <window> <signal>
    BenchmarkParams params;
    // Defaults
    params.target_ip = "0.0.0.0";
    params.total_size = DEFAULT_TOTAL_SIZE;
    params.chunk_size = DEFAULT_CHUNK_SIZE;
    params.window_size = DEFAULT_WINDOW;
    params.signal_ratio = DEFAULT_SIGNAL;
    
    if (argc >= 2) params.target_ip = argv[1];
    if (argc >= 3) params.total_size = std::stoull(argv[2]);
    if (argc >= 4) params.chunk_size = std::stoull(argv[3]);
    if (argc >= 5) params.window_size = std::stoi(argv[4]);
    if (argc >= 6) params.signal_ratio = std::stoi(argv[5]);

    if (rank == 0) {
        run_server(params.total_size);
    } else {
        run_client(rank, params);
    }

    MPI_Finalize();
    return 0;
}
