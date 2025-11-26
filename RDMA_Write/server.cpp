#include "rdma_common.h"
#include <fcntl.h>

struct RDMAContext {
    struct ibv_context* context;
    struct ibv_pd* pd;
    struct ibv_mr* mr;
    struct ibv_cq* cq;
    struct ibv_qp* qp;
    char* buffer;
    int sockfd;
    int connfd;
};

void cleanup(RDMAContext* ctx) {
    if (ctx->qp) ibv_destroy_qp(ctx->qp);
    if (ctx->cq) ibv_destroy_cq(ctx->cq);
    if (ctx->mr) ibv_dereg_mr(ctx->mr);
    if (ctx->buffer) free(ctx->buffer);
    if (ctx->pd) ibv_dealloc_pd(ctx->pd);
    if (ctx->context) ibv_close_device(ctx->context);
    if (ctx->connfd > 0) close(ctx->connfd);
    if (ctx->sockfd > 0) close(ctx->sockfd);
}

void create_qp(RDMAContext* ctx) {
    struct ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = ctx->cq;
    qp_init_attr.recv_cq = ctx->cq;
    qp_init_attr.cap.max_send_wr = 20; // Increased SQ depth
    qp_init_attr.cap.max_recv_wr = 20;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;
    qp_init_attr.qp_type = IBV_QPT_RC;

    ctx->qp = ibv_create_qp(ctx->pd, &qp_init_attr);
    if (!ctx->qp) { perror("ibv_create_qp"); exit(1); }
}

void modify_qp_to_rts(struct ibv_qp* qp, uint32_t remote_qpn, uint16_t remote_lid, union ibv_gid remote_gid) {
    struct ibv_qp_attr attr = {};
    int flags;

    attr.qp_state = IBV_QPS_INIT;
    attr.port_num = IB_PORT;
    attr.pkey_index = 0;
    attr.qp_access_flags = IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE;
    flags = IBV_QP_STATE | IBV_QP_PKEY_INDEX | IBV_QP_PORT | IBV_QP_ACCESS_FLAGS;
    if (ibv_modify_qp(qp, &attr, flags)) { perror("modify INIT"); exit(1); }

    memset(&attr, 0, sizeof(attr));
    attr.qp_state = IBV_QPS_RTR;
    attr.path_mtu = IBV_MTU_1024;
    attr.dest_qp_num = remote_qpn;
    attr.rq_psn = 0;
    attr.max_dest_rd_atomic = 1;
    attr.min_rnr_timer = 12;
    attr.ah_attr.is_global = 1;
    attr.ah_attr.grh.dgid = remote_gid;
    attr.ah_attr.grh.sgid_index = GID_IDX;
    attr.ah_attr.grh.hop_limit = 1;
    attr.ah_attr.sl = 0;
    attr.ah_attr.src_path_bits = 0;
    attr.ah_attr.port_num = IB_PORT;
    flags = IBV_QP_STATE | IBV_QP_AV | IBV_QP_PATH_MTU | IBV_QP_DEST_QPN |
            IBV_QP_RQ_PSN | IBV_QP_MAX_DEST_RD_ATOMIC | IBV_QP_MIN_RNR_TIMER;
    if (ibv_modify_qp(qp, &attr, flags)) { perror("modify RTR"); exit(1); }

    memset(&attr, 0, sizeof(attr));
    attr.qp_state = IBV_QPS_RTS;
    attr.timeout = 14;
    attr.retry_cnt = 7;
    attr.rnr_retry = 7;
    attr.sq_psn = 0;
    attr.max_rd_atomic = 1;
    flags = IBV_QP_STATE | IBV_QP_TIMEOUT | IBV_QP_RETRY_CNT |
            IBV_QP_RNR_RETRY | IBV_QP_SQ_PSN | IBV_QP_MAX_QP_RD_ATOMIC;
    if (ibv_modify_qp(qp, &attr, flags)) { perror("modify RTS"); exit(1); }
}

int main() {
    RDMAContext ctx = {};
    struct sockaddr_in serv_addr, cli_addr;
    socklen_t clilen = sizeof(cli_addr);

    ctx.sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (ctx.sockfd < 0) { perror("socket"); return 1; }
    int opt = 1;
    setsockopt(ctx.sockfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_addr.s_addr = INADDR_ANY;
    serv_addr.sin_port = htons(PORT);

    if (bind(ctx.sockfd, (struct sockaddr*)&serv_addr, sizeof(serv_addr)) < 0) { perror("bind"); return 1; }
    listen(ctx.sockfd, 1);
    
    DEBUG("Server listening on port " << PORT);
    ctx.connfd = accept(ctx.sockfd, (struct sockaddr*)&cli_addr, &clilen);
    if (ctx.connfd < 0) { perror("accept"); return 1; }
    DEBUG("Client connected.");

    struct ibv_device** dev_list = ibv_get_device_list(NULL);
    if (!dev_list) return 1;
    ctx.context = ibv_open_device(dev_list[0]);
    ibv_free_device_list(dev_list);

    ctx.pd = ibv_alloc_pd(ctx.context);
    ctx.cq = ibv_create_cq(ctx.context, 20, NULL, NULL, 0);

    if (posix_memalign((void**)&ctx.buffer, 4096, RDMA_BUFFER_SIZE) != 0) return 1;
    memset(ctx.buffer, 0, RDMA_BUFFER_SIZE);

    ctx.mr = ibv_reg_mr(ctx.pd, ctx.buffer, RDMA_BUFFER_SIZE, IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
    create_qp(&ctx);

    struct QPInfo local_qp_info = {};
    struct ibv_port_attr port_attr;
    ibv_query_port(ctx.context, IB_PORT, &port_attr);
    local_qp_info.lid = htons(port_attr.lid);
    local_qp_info.qp_num = htonl(ctx.qp->qp_num);
    local_qp_info.psn = htonl(0);
    
    union ibv_gid temp_gid;
    ibv_query_gid(ctx.context, IB_PORT, GID_IDX, &temp_gid);
    local_qp_info.gid = temp_gid;

    struct QPInfo remote_qp_info;
    sock_sync_write(ctx.connfd, &local_qp_info, sizeof(local_qp_info));
    sock_sync_read(ctx.connfd, &remote_qp_info, sizeof(remote_qp_info));
    modify_qp_to_rts(ctx.qp, ntohl(remote_qp_info.qp_num), ntohs(remote_qp_info.lid), remote_qp_info.gid);

    struct MRInfo local_mr_info;
    local_mr_info.addr = htonll_u64((uint64_t)ctx.buffer);
    local_mr_info.rkey = htonl(ctx.mr->rkey);
    local_mr_info.size = htonl(RDMA_BUFFER_SIZE);
    sock_sync_write(ctx.connfd, &local_mr_info, sizeof(local_mr_info));

    FILE* fp = fopen("output.dat", "wb");
    if (!fp) return 1;

    ControlMsg msg;
    while (true) {
        sock_sync_read(ctx.connfd, &msg, sizeof(msg));
        if (msg.type == MSG_DONE) break;
        
        if (msg.type == MSG_CHUNK_READY) {
            uint64_t len = ntohll_u64(msg.data_size);
            uint64_t offset = ntohll_u64(msg.offset);
            
            // Move pointer to the correct offset in the buffer
            if (offset + len > RDMA_BUFFER_SIZE) {
                ERROR("Offset overflow!");
                break;
            }

            fwrite(ctx.buffer + offset, 1, len, fp);
            
            ControlMsg ack;
            ack.type = MSG_ACK;
            // Echo back offset so client knows which slot is free
            ack.offset = msg.offset; 
            sock_sync_write(ctx.connfd, &ack, sizeof(ack));
        }
    }

    fclose(fp);
    cleanup(&ctx);
    DEBUG("Finished.");
    return 0;
}