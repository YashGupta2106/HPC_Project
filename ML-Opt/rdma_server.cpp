#include "rdma_common.h"
#include <sys/mman.h>
#include <fcntl.h>
#include <iostream>
#include <ctime>

void print_usage(const char *prog) {
    printf("Usage: %s [options]\n", prog);
    printf("Options:\n");
    printf("  -p <port>          Port number (default: %d)\n", DEFAULT_PORT);
    printf("  -s <size>          Buffer size in MB (default: 4096 MB)\n");
    printf("  -o <output>        Output file path (default: received_file)\n");
    printf("  -h                 Show this help\n");
}

int main(int argc, char **argv) {
    rdma_config config = {DEFAULT_CHUNK_SIZE, DEFAULT_WINDOW_SIZE, DEFAULT_SIGNALED_RATIO, DEFAULT_PORT};
    size_t buffer_size_mb = 1024; // Reduced from 4096 to avoid OOM on standard VMs
    const char *output_file = "received_file";
    
    // Parse arguments
    int opt;
    while ((opt = getopt(argc, argv, "p:s:o:h")) != -1) {
        switch (opt) {
            case 'p': config.port = atoi(optarg); break;
            case 's': buffer_size_mb = atoi(optarg); break;
            case 'o': output_file = optarg; break;
            case 'h': print_usage(argv[0]); return 0;
            default: print_usage(argv[0]); return 1;
        }
    }
    
    size_t buffer_size = buffer_size_mb * 1024ULL * 1024ULL;
    
    printf("=== RDMA Server (RDMA_WRITE Receiver) ===\n");
    printf("Port: %d, Buffer: %zu MB\n", config.port, buffer_size_mb);
    
    // Step 1: Setup socket for rendezvous
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        perror("socket");
        return 1;
    }
    
    int optval = 1;
    setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval));
    
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(config.port);
    addr.sin_addr.s_addr = INADDR_ANY;
    
    if (bind(sockfd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }
    
    if (listen(sockfd, 1) < 0) {
        perror("listen");
        return 1;
    }
    
    printf("Listening on port %d...\n", config.port);
    
    int client_sock = accept(sockfd, NULL, NULL);
    if (client_sock < 0) {
        perror("accept");
        return 1;
    }
    printf("Client connected\n");
    
    // Step 2: Setup RDMA resources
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
    struct ibv_cq *cq = ibv_create_cq(ctx, 128, NULL, NULL, 0);
    
    struct ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = cq;
    qp_init_attr.recv_cq = cq;
    qp_init_attr.qp_type = IBV_QPT_RC;
    qp_init_attr.cap.max_send_wr = 128;
    qp_init_attr.cap.max_recv_wr = 128;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;
    
    struct ibv_qp *qp = ibv_create_qp(pd, &qp_init_attr);
    if (!qp) {
        perror("ibv_create_qp");
        return 1;
    }
    
    // Step 3: Allocate and register large buffer
    void *buffer = mmap(NULL, buffer_size, PROT_READ | PROT_WRITE, 
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
    if (buffer == MAP_FAILED) {
        printf("Hugepages not available, using regular pages\n");
        buffer = mmap(NULL, buffer_size, PROT_READ | PROT_WRITE, 
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (buffer == MAP_FAILED) {
            perror("mmap");
            return 1;
        }
    } else {
        printf("Using hugepages for buffer\n");
    }
    
    struct ibv_mr *mr = ibv_reg_mr(pd, buffer, buffer_size, 
                                   IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
    if (!mr) {
        perror("ibv_reg_mr");
        return 1;
    }
    
    printf("Registered MR: addr=%p, size=%zu MB, rkey=0x%x\n", 
           buffer, buffer_size/(1024*1024), mr->rkey);
    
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
    if (sock_sync_data(client_sock, sizeof(conn_info), 
                      (char*)&local_info, (char*)&remote_info) < 0) {
        fprintf(stderr, "Failed to exchange connection info\n");
        return 1;
    }
    
    modify_qp_to_rtr(qp, remote_info.qp_num, remote_info.lid, remote_info.gid, 1);
    modify_qp_to_rts(qp);
    
    printf("QP connected (QPN: %u)\n", qp->qp_num);
    
    // Step 5: Send rendezvous message with rkey
    rdma_rendezvous_msg rdv_msg = {};
    rdv_msg.remote_addr = (uint64_t)buffer;
    rdv_msg.rkey = mr->rkey;
    rdv_msg.file_size = buffer_size;
    
    if (write(client_sock, &rdv_msg, sizeof(rdv_msg)) != sizeof(rdv_msg)) {
        perror("write rendezvous");
        return 1;
    }
    
    printf("Sent rendezvous: addr=0x%lx, rkey=0x%x\n", rdv_msg.remote_addr, rdv_msg.rkey);
    
    // Step 6: Wait for transfer completion signal
    uint64_t actual_file_size;
    if (read(client_sock, &actual_file_size, sizeof(actual_file_size)) != sizeof(actual_file_size)) {
        perror("read completion");
        return 1;
    }
    
    printf("Transfer complete! Received %lu bytes (%.2f MB)\n", 
           actual_file_size, actual_file_size / (1024.0 * 1024.0));
    
    // Step 7: Write to file
    int fd = open(output_file, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) {
        perror("open output file");
        return 1;
    }
    
    ssize_t written = write(fd, buffer, actual_file_size);
    close(fd);
    
    if (written == (ssize_t)actual_file_size) {
        printf("Saved to: %s\n", output_file);
    } else {
        fprintf(stderr, "Failed to write complete file\n");
    }
    
    // Cleanup
    ibv_dereg_mr(mr);
    munmap(buffer, buffer_size);
    ibv_destroy_qp(qp);
    ibv_destroy_cq(cq);
    ibv_dealloc_pd(pd);
    ibv_close_device(ctx);
    ibv_free_device_list(dev_list);
    close(client_sock);
    close(sockfd);
    
    printf("Server shutdown complete\n");
    return 0;
}