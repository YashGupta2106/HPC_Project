#include "rdma_common.h"
#include "telemetry.h"
#include "inference.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <iostream>
#include <ctime>
#include <vector>
#include <numeric>

// Global telemetry object
Telemetry g_telemetry;


void print_usage(const char *prog) {
    printf("Usage: %s <server_ip> <file_path> [options]\n", prog);
    printf("Options:\n");
    printf("  -p <port>          Port number (default: %d)\n", DEFAULT_PORT);
    printf("  -c <size>          Chunk size in KB (default: %d KB)\n", DEFAULT_CHUNK_SIZE/1024);
    printf("  -w <window>        Window size (default: %d)\n", DEFAULT_WINDOW_SIZE);
    printf("  -r <ratio>         Signaled ratio (default: %d)\n", DEFAULT_SIGNALED_RATIO);
    printf("  -n <concurrency>   Simulated concurrency count (default: 1)\n");
    printf("  -m <model_path>    Path to ONNX model (default: model.onnx)\n");
    printf("  -S                 Enable Shadow Mode (log decision but don't apply)\n");
    printf("  -h                 Show this help\n");
}

int main(int argc, char **argv) {
    if (argc < 3) {
        print_usage(argv[0]);
        return 1;
    }
    
    const char *server_ip = argv[1];
    const char *file_path = argv[2];
    
    rdma_config config = {DEFAULT_CHUNK_SIZE, DEFAULT_WINDOW_SIZE, DEFAULT_SIGNALED_RATIO, DEFAULT_PORT};
    int concurrency = 1;
    std::string model_path = "model.onnx";
    bool shadow_mode = false;
    
    // Parse options
    int opt;
    optind = 3;
    while ((opt = getopt(argc, argv, "p:c:w:r:n:m:Sh")) != -1) {
        switch (opt) {
            case 'p': config.port = atoi(optarg); break;
            case 'c': config.chunk_size = atoi(optarg) * 1024; break;
            case 'w': config.window_size = atoi(optarg); break;
            case 'r': config.signaled_ratio = atoi(optarg); break;
            case 'n': concurrency = atoi(optarg); break;
            case 'm': model_path = optarg; break;
            case 'S': shadow_mode = true; break;
            case 'h': print_usage(argv[0]); return 0;
            default: print_usage(argv[0]); return 1;
        }
    }
    
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("=== RDMA Client (RDMA_WRITE Sender) ===\n");
    printf("Server: %s:%d\n", server_ip, config.port);
    printf("File: %s\n", file_path);
    printf("Chunk: %zu KB, Window: %d, Signaled ratio: 1/%d\n",
           config.chunk_size/1024, config.window_size, config.signaled_ratio);
    
    // Step 1: Open and mmap file
    int fd = open(file_path, O_RDONLY);
    if (fd < 0) {
        perror("open file");
        return 1;
    }
    
    struct stat st;
    fstat(fd, &st);
    size_t file_size = st.st_size;
    
    printf("File size: %zu bytes (%.2f MB)\n", file_size, file_size / (1024.0 * 1024.0));
    
    void *file_buf = mmap(NULL, file_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (file_buf == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    
    // Step 2: Connect to server
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        perror("socket");
        return 1;
    }
    
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(config.port);
    inet_pton(AF_INET, server_ip, &addr.sin_addr);
    
    if (connect(sockfd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("connect");
        return 1;
    }
    
    printf("Connected to server\n");
    
    // Step 3: Setup RDMA resources
    struct ibv_device **dev_list = ibv_get_device_list(NULL);
    if (!dev_list) {
        perror("ibv_get_device_list");
        return 1;
    }
    if (!dev_list[0]) {
        fprintf(stderr, "No RDMA devices found\n");
        return 1;
    }
    
    struct ibv_context *ctx = ibv_open_device(dev_list[0]);
    if (!ctx) {
        perror("ibv_open_device");
        return 1;
    }
    
    printf("Using device: %s\n", ibv_get_device_name(dev_list[0]));
    
    struct ibv_pd *pd = ibv_alloc_pd(ctx);
    struct ibv_cq *cq = ibv_create_cq(ctx, config.window_size * 2, NULL, NULL, 0);
    
    struct ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = cq;
    qp_init_attr.recv_cq = cq;
    qp_init_attr.qp_type = IBV_QPT_RC;
    qp_init_attr.cap.max_send_wr = config.window_size * 2;
    qp_init_attr.cap.max_recv_wr = 16;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;
    
    struct ibv_qp *qp = ibv_create_qp(pd, &qp_init_attr);
    if (!qp) {
        perror("ibv_create_qp");
        return 1;
    }
    
    // Register local buffer
    // Note: We only need to read from this buffer for sending.
    // Using 0 as access flags implies local read access.
    struct ibv_mr *mr = ibv_reg_mr(pd, file_buf, file_size, 0);
    if (!mr) {
        perror("ibv_reg_mr");
        return 1;
    }
    
    // Step 4: QP state transitions and connection exchange
    struct ibv_port_attr port_attr;
    ibv_query_port(ctx, 1, &port_attr);
    
    modify_qp_to_init(qp, 1);
    
    conn_info local_info = {};
    local_info.qp_num = qp->qp_num;
    local_info.lid = port_attr.lid;
    
    union ibv_gid gid;
    ibv_query_gid(ctx, 1, 0, &gid);
    memcpy(local_info.gid, &gid, 16);
    
    conn_info remote_info;
    if (sock_sync_data(sockfd, sizeof(conn_info), 
                      (char*)&local_info, (char*)&remote_info) < 0) {
        fprintf(stderr, "Failed to exchange connection info\n");
        return 1;
    }
    
    modify_qp_to_rtr(qp, remote_info.qp_num, remote_info.lid, remote_info.gid, 1);
    modify_qp_to_rts(qp);
    
    printf("QP connected (QPN: %u)\n", qp->qp_num);
    
    // Step 5: Receive rendezvous message
    rdma_rendezvous_msg rdv_msg;
    if (read(sockfd, &rdv_msg, sizeof(rdv_msg)) != sizeof(rdv_msg)) {
        perror("read rendezvous");
        return 1;
    }
    
    printf("Received rendezvous: remote_addr=0x%lx, rkey=0x%x\n", 
           rdv_msg.remote_addr, rdv_msg.rkey);
    
    // Step 5.5: Probing and Inference
    double rtt_ms = 0.0; // RTT probe removed to avoid deadlock with existing server
    double bw_est = 0.0;
    double cpu_load = g_telemetry.get_cpu_usage(); // Baseline CPU

    // Note: Active probing (Ping-Pong) requires server-side changes. 
    // Skipping for now to keep server minimal.
    
    printf("Probe: RTT=%.3f ms, CPU=%.1f%%\n", rtt_ms, cpu_load);

    // Run Inference
    OnnxInference inference(model_path);
    rdma_config model_config = config;
    if (inference.predict(rtt_ms, cpu_load, bw_est, file_size, concurrency, model_config)) {
        printf("Model suggests: Chunk=%zu KB, Win=%d, Ratio=1/%d\n", 
               model_config.chunk_size/1024, model_config.window_size, model_config.signaled_ratio);
        
        if (!shadow_mode) {
            config = model_config;
            printf("Applied model configuration.\n");
        } else {
            printf("Shadow Mode: Keeping default configuration.\n");
        }
    } else {
        printf("Model inference skipped or failed (using defaults).\n");
    }

    // Step 6: Perform RDMA_WRITE with sliding window
    size_t total_sent = 0;
    int outstanding = 0;
    int wr_id = 0;
    
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    
    printf("Starting RDMA WRITE transfer...\n");
    
    while (total_sent < file_size || outstanding > 0) {
        // Post new WRs if window allows and data remains
        while (outstanding < config.window_size && total_sent < file_size) {
            size_t chunk = (file_size - total_sent < config.chunk_size) ? 
                          (file_size - total_sent) : config.chunk_size;
            
            struct ibv_sge sge = {};
            sge.addr = (uint64_t)file_buf + total_sent;
            sge.length = chunk;
            sge.lkey = mr->lkey;
            
            struct ibv_send_wr wr = {};
            struct ibv_send_wr *bad_wr;
            wr.wr_id = wr_id++;
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.opcode = IBV_WR_RDMA_WRITE;
            wr.wr.rdma.remote_addr = rdv_msg.remote_addr + total_sent;
            wr.wr.rdma.rkey = rdv_msg.rkey;
            
            // Signal every Nth WR or last WR
            if ((wr.wr_id % config.signaled_ratio == 0) || 
                (total_sent + chunk >= file_size)) {
                wr.send_flags = IBV_SEND_SIGNALED;
            }
            
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                perror("ibv_post_send");
                return 1;
            }
            
            // Telemetry
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            ChunkStats stats;
            stats.timestamp = now.tv_sec + now.tv_nsec / 1e9;
            stats.chunk_size = chunk;
            stats.outstanding_wrs = outstanding;
            stats.cpu_usage = g_telemetry.get_cpu_usage();
            stats.rtt_estimate = rtt_ms;
            stats.bw_estimate = bw_est;
            stats.file_size = file_size;
            stats.concurrency = concurrency;
            stats.window_size = config.window_size;
            stats.signaled_ratio = config.signaled_ratio;
            g_telemetry.log_chunk(stats);

            total_sent += chunk;
            outstanding++;
        }
        
        // Poll for completions
        struct ibv_wc wc[16];
        int n = ibv_poll_cq(cq, 16, wc);
        if (n < 0) {
            perror("ibv_poll_cq");
            return 1;
        }
        
        for (int i = 0; i < n; i++) {
            if (wc[i].status != IBV_WC_SUCCESS) {
                fprintf(stderr, "WC failed: %s\n", ibv_wc_status_str(wc[i].status));
                return 1;
            }
            // Each signaled completion covers multiple unsignaled WRs
            outstanding -= config.signaled_ratio;
            if (outstanding < 0) outstanding = 0;
        }
    }
    
    clock_gettime(CLOCK_MONOTONIC, &end);
    double elapsed = (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;
    double throughput = (file_size / (1024.0 * 1024.0)) / elapsed;
    
    printf("\n=== Transfer Complete ===\n");
    printf("Bytes sent: %zu (%.2f MB)\n", file_size, file_size / (1024.0 * 1024.0));
    printf("Time: %.3f seconds\n", elapsed);
    printf("Throughput: %.2f MB/s\n", throughput);
    
    // Step 7: Notify server of completion
    if (write(sockfd, &file_size, sizeof(file_size)) != sizeof(file_size)) {
        perror("write completion");
        return 1;
    }
    
    // Cleanup
    ibv_dereg_mr(mr);
    munmap(file_buf, file_size);
    close(fd);
    ibv_destroy_qp(qp);
    ibv_destroy_cq(cq);
    ibv_dealloc_pd(pd);
    ibv_close_device(ctx);
    ibv_free_device_list(dev_list);
    close(sockfd);
    
    printf("Client shutdown complete\n");
    
    // Save telemetry
    g_telemetry.save_to_jsonl("client_telemetry.jsonl");
    
    return 0;
}