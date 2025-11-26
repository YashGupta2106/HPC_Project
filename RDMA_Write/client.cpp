#include "rdma_common.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <chrono>
#include <poll.h>

struct RDMAContext {
    struct ibv_context* context;
    struct ibv_pd* pd;
    struct ibv_mr* mr;
    struct ibv_cq* cq;
    struct ibv_qp* qp;
    char* buffer;
    int sockfd;
};

void cleanup(RDMAContext* ctx) {
    if (ctx->qp) ibv_destroy_qp(ctx->qp);
    if (ctx->cq) ibv_destroy_cq(ctx->cq);
    if (ctx->mr) ibv_dereg_mr(ctx->mr);
    if (ctx->buffer) free(ctx->buffer);
    if (ctx->pd) ibv_dealloc_pd(ctx->pd);
    if (ctx->context) ibv_close_device(ctx->context);
    if (ctx->sockfd > 0) close(ctx->sockfd);
}

void create_qp(RDMAContext* ctx) {
    struct ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = ctx->cq;
    qp_init_attr.recv_cq = ctx->cq;
    qp_init_attr.cap.max_send_wr = 20; // Increased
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

const int WINDOW_SIZE = 8;

struct Slot {
    bool in_use;
    size_t chunk_len;
    uint64_t offset;
};

int main(int argc, char* argv[]) {
    if (argc != 4) {
        std::cerr << "Usage: " << argv[0] << " <server_ip> <filename> <chunk_size_bytes>" << std::endl;
        return 1;
    }

    const char* server_ip = argv[1];
    const char* filename = argv[2];
    size_t config_chunk_size = std::stoull(argv[3]);

    if (config_chunk_size * WINDOW_SIZE > RDMA_BUFFER_SIZE) {
        std::cerr << "Error: Window * ChunkSize exceeds buffer. Max: " << RDMA_BUFFER_SIZE << std::endl;
        return 1;
    }

    RDMAContext ctx = {};

    int fd = open(filename, O_RDONLY);
    if (fd < 0) { perror("open"); return 1; }
    struct stat st;
    fstat(fd, &st);
    size_t file_size = st.st_size;

    // TCP Setup
    ctx.sockfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in serv_addr;
    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons(PORT);
    inet_pton(AF_INET, server_ip, &serv_addr.sin_addr);

    if (connect(ctx.sockfd, (struct sockaddr*)&serv_addr, sizeof(serv_addr)) < 0) {
        perror("connect"); return 1;
    }

    // RDMA Setup
    struct ibv_device** dev_list = ibv_get_device_list(NULL);
    if (!dev_list) return 1;
    ctx.context = ibv_open_device(dev_list[0]);
    ibv_free_device_list(dev_list);

    ctx.pd = ibv_alloc_pd(ctx.context);
    ctx.cq = ibv_create_cq(ctx.context, 20, NULL, NULL, 0);

    if (posix_memalign((void**)&ctx.buffer, 4096, RDMA_BUFFER_SIZE) != 0) return 1;
    ctx.mr = ibv_reg_mr(ctx.pd, ctx.buffer, RDMA_BUFFER_SIZE, IBV_ACCESS_LOCAL_WRITE);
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
    sock_sync_write(ctx.sockfd, &local_qp_info, sizeof(local_qp_info));
    sock_sync_read(ctx.sockfd, &remote_qp_info, sizeof(remote_qp_info));
    modify_qp_to_rts(ctx.qp, ntohl(remote_qp_info.qp_num), ntohs(remote_qp_info.lid), remote_qp_info.gid);

    struct MRInfo server_mr;
    sock_sync_read(ctx.sockfd, &server_mr, sizeof(server_mr));
    uint64_t server_addr = ntohll_u64(server_mr.addr);
    uint32_t server_rkey = ntohl(server_mr.rkey);

    auto start_time = std::chrono::high_resolution_clock::now();

    // --- PIPELINE LOGIC ---
    Slot slots[WINDOW_SIZE];
    for(int i=0; i<WINDOW_SIZE; ++i) slots[i].in_use = false;
    
    size_t bytes_sent = 0;
    int credits = WINDOW_SIZE;
    int current_slot_idx = 0;
    bool finished_reading = false;

    // Use poll() to check for ACKs without blocking
    struct pollfd pfd;
    pfd.fd = ctx.sockfd;
    pfd.events = POLLIN;

    while (bytes_sent < file_size || credits < WINDOW_SIZE) {
        
        // 1. Post Writes if credits available and data remaining
        if (credits > 0 && !finished_reading) {
            
            // Find next free slot (simple round robin usually works if credits match)
            int slot = -1;
            for(int i=0; i<WINDOW_SIZE; ++i) {
                if (!slots[i].in_use) { slot = i; break; }
            }

            if (slot != -1) {
                size_t current_chunk = config_chunk_size;
                if (file_size - bytes_sent < current_chunk) {
                    current_chunk = file_size - bytes_sent;
                }

                uint64_t offset = slot * config_chunk_size; // Separate buffer area
                
                ssize_t bytes_read = read(fd, ctx.buffer + offset, current_chunk);
                if (bytes_read <= 0) {
                    finished_reading = true;
                } else {
                    // Post RDMA
                    struct ibv_sge sge;
                    sge.addr = (uint64_t)(ctx.buffer + offset);
                    sge.length = bytes_read;
                    sge.lkey = ctx.mr->lkey;

                    struct ibv_send_wr wr, *bad_wr = NULL;
                    memset(&wr, 0, sizeof(wr));
                    wr.wr_id = slot; // Store slot ID in WR
                    wr.opcode = IBV_WR_RDMA_WRITE;
                    wr.sg_list = &sge;
                    wr.num_sge = 1;
                    wr.send_flags = IBV_SEND_SIGNALED;
                    wr.wr.rdma.remote_addr = server_addr + offset; // Write to same offset on server
                    wr.wr.rdma.rkey = server_rkey;

                    if (ibv_post_send(ctx.qp, &wr, &bad_wr)) { perror("ibv_post_send"); break; }
                    
                    slots[slot].in_use = true;
                    slots[slot].chunk_len = bytes_read;
                    slots[slot].offset = offset;
                    
                    bytes_sent += bytes_read;
                    credits--;
                }
            }
        }

        // 2. Poll CQ (Check for completions)
        struct ibv_wc wc[WINDOW_SIZE];
        int n = ibv_poll_cq(ctx.cq, WINDOW_SIZE, wc);
        if (n > 0) {
            for(int i=0; i<n; ++i) {
                if (wc[i].status != IBV_WC_SUCCESS) { std::cerr << "RDMA Error" << std::endl; exit(1); }
                
                // WR completed -> Send TCP notification
                int completed_slot = wc[i].wr_id;
                ControlMsg msg;
                msg.type = MSG_CHUNK_READY;
                msg.data_size = htonll_u64(slots[completed_slot].chunk_len);
                msg.offset = htonll_u64(slots[completed_slot].offset);
                sock_sync_write(ctx.sockfd, &msg, sizeof(msg));
            }
        }

        // 3. Poll TCP (Check for ACKs)
        int ret = poll(&pfd, 1, 0); // Non-blocking check
        if (ret > 0) {
            if (pfd.revents & POLLIN) {
                ControlMsg ack;
                // We might receive multiple ACKs, but let's read one at a time to be safe/simple
                ssize_t r = read(ctx.sockfd, &ack, sizeof(ack));
                if (r == sizeof(ack) && ack.type == MSG_ACK) {
                    // Server processed a chunk. Find which slot corresponds to this offset?
                    // Actually, we just need to free *a* slot? 
                    // To be safe, look up which slot had this offset.
                    uint64_t ack_offset = ntohll_u64(ack.offset);
                    // Find the slot with this offset
                    for(int i=0; i<WINDOW_SIZE; ++i) {
                        if (slots[i].in_use && slots[i].offset == ack_offset) {
                            slots[i].in_use = false;
                            credits++;
                            break;
                        }
                    }
                }
            }
        }
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double> diff = end_time - start_time;
    double seconds = diff.count();
    double mbps = (bytes_sent / (1024.0 * 1024.0)) / seconds;

    std::cout << seconds << "," << mbps << std::endl;

    ControlMsg fin;
    fin.type = MSG_DONE;
    sock_sync_write(ctx.sockfd, &fin, sizeof(fin));
    
    close(fd);
    cleanup(&ctx);
    return 0;
}