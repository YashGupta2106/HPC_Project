#ifndef RDMA_COMMON_H
#define RDMA_COMMON_H

#include <infiniband/verbs.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <cstring>
#include <cstdio>
#include <cstdlib>

// Default configuration
#define DEFAULT_PORT 18515
#define DEFAULT_CHUNK_SIZE (1024 * 1024)  // 1MB
#define DEFAULT_WINDOW_SIZE 16
#define DEFAULT_SIGNALED_RATIO 8
#define MAX_BUFFER_SIZE (1ULL << 32)  // 4GB max

// Rendezvous message structure
struct rdma_rendezvous_msg {
    uint64_t remote_addr;
    uint32_t rkey;
    uint64_t file_size;
};

// Configuration structure
struct rdma_config {
    size_t chunk_size;
    int window_size;
    int signaled_ratio;
    int port;
};

// RDMA context
struct rdma_context {
    struct ibv_context *ctx;
    struct ibv_pd *pd;
    struct ibv_cq *cq;
    struct ibv_qp *qp;
    struct ibv_mr *mr;
    void *buf;
    size_t buf_size;
};

// Helper function to modify QP to INIT state
static inline int modify_qp_to_init(struct ibv_qp *qp, int port_num) {
    struct ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_INIT;
    attr.port_num = port_num;
    attr.pkey_index = 0;
    attr.qp_access_flags = IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE | IBV_ACCESS_REMOTE_READ;
    
    int flags = IBV_QP_STATE | IBV_QP_PKEY_INDEX | IBV_QP_PORT | IBV_QP_ACCESS_FLAGS;
    return ibv_modify_qp(qp, &attr, flags);
}

// Helper function to modify QP to RTR state
static inline int modify_qp_to_rtr(struct ibv_qp *qp, uint32_t remote_qpn, uint16_t dlid, uint8_t *dgid, int port_num) {
    struct ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_RTR;
    attr.path_mtu = IBV_MTU_1024;
    attr.dest_qp_num = remote_qpn;
    attr.rq_psn = 0;
    attr.max_dest_rd_atomic = 1;
    attr.min_rnr_timer = 12;
    attr.ah_attr.is_global = 1;
    attr.ah_attr.dlid = dlid;
    attr.ah_attr.sl = 0;
    attr.ah_attr.src_path_bits = 0;
    attr.ah_attr.port_num = port_num;
    
    if (dgid) {
        memcpy(&attr.ah_attr.grh.dgid, dgid, 16);
        attr.ah_attr.grh.flow_label = 0;
        attr.ah_attr.grh.hop_limit = 255;
        attr.ah_attr.grh.sgid_index = 0;
        attr.ah_attr.grh.traffic_class = 0;
    }
    
    int flags = IBV_QP_STATE | IBV_QP_AV | IBV_QP_PATH_MTU | IBV_QP_DEST_QPN |
                IBV_QP_RQ_PSN | IBV_QP_MAX_DEST_RD_ATOMIC | IBV_QP_MIN_RNR_TIMER;
    return ibv_modify_qp(qp, &attr, flags);
}

// Helper function to modify QP to RTS state
static inline int modify_qp_to_rts(struct ibv_qp *qp) {
    struct ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_RTS;
    attr.timeout = 14;
    attr.retry_cnt = 7;
    attr.rnr_retry = 7;
    attr.sq_psn = 0;
    attr.max_rd_atomic = 1;
    
    int flags = IBV_QP_STATE | IBV_QP_TIMEOUT | IBV_QP_RETRY_CNT |
                IBV_QP_RNR_RETRY | IBV_QP_SQ_PSN | IBV_QP_MAX_QP_RD_ATOMIC;
    return ibv_modify_qp(qp, &attr, flags);
}

// Connection exchange message
struct conn_info {
    uint32_t qp_num;
    uint16_t lid;
    uint8_t gid[16];
};

// Socket helper functions
static inline int sock_sync_data(int sock, int xfer_size, char *local_data, char *remote_data) {
    int rc;
    int read_bytes = 0;
    int total_read_bytes = 0;
    
    rc = write(sock, local_data, xfer_size);
    if (rc < xfer_size) {
        fprintf(stderr, "Failed writing data during sock_sync_data\n");
        return -1;
    }
    
    while (total_read_bytes < xfer_size) {
        read_bytes = read(sock, remote_data + total_read_bytes, xfer_size - total_read_bytes);
        if (read_bytes > 0)
            total_read_bytes += read_bytes;
        else
            return -1;
    }
    return 0;
}

#endif // RDMA_COMMON_H