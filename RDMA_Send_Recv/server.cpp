#include "common.h"

// Constants
#define RECV_BUFFER_COUNT 128 // Number of pre-posted receive buffers
#define BUFFER_SIZE (4 * 1024 * 1024) // Max chunk size supported (4MB)

struct RDMAContext {
    ibv_context *ctx;
    ibv_pd *pd;
    ibv_cq *cq;
    ibv_qp *qp;
    
    std::vector<ibv_mr*> recv_mrs;
    std::vector<char*> recv_buffers;
    
    // For control messages
    ibv_mr *send_mr;
    char *send_buffer;
};

// Global RDMA device context (shared across threads for device lookup)
ibv_context* g_ibv_ctx = nullptr;
ibv_pd* g_pd = nullptr;
std::mutex g_rdma_mutex;

// Initialize global RDMA resources (Device and PD)
bool init_global_rdma() {
    int num_devices;
    ibv_device **dev_list = ibv_get_device_list(&num_devices);
    if (!dev_list || num_devices == 0) {
        std::cerr << "❌ Failed to get RDMA devices\n";
        return false;
    }

    g_ibv_ctx = ibv_open_device(dev_list[0]);
    if (!g_ibv_ctx) {
        std::cerr << "❌ Failed to open RDMA device\n";
        ibv_free_device_list(dev_list);
        return false;
    }
    
    std::cout << "✓ Using RDMA device: " << ibv_get_device_name(dev_list[0]) << "\n";

    g_pd = ibv_alloc_pd(g_ibv_ctx);
    if (!g_pd) {
        std::cerr << "❌ Failed to allocate protection domain\n";
        ibv_close_device(g_ibv_ctx);
        return false;
    }

    ibv_free_device_list(dev_list);
    return true;
}

// Initialize per-client RDMA resources
RDMAContext* init_client_rdma() {
    RDMAContext *rctx = new RDMAContext();
    rctx->ctx = g_ibv_ctx;
    rctx->pd = g_pd;

    // Create Completion Queue
    rctx->cq = ibv_create_cq(rctx->ctx, RECV_BUFFER_COUNT * 2, nullptr, nullptr, 0);
    if (!rctx->cq) {
        std::cerr << "❌ Failed to create CQ\n";
        delete rctx;
        return nullptr;
    }

    // Create Queue Pair
    ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = rctx->cq;
    qp_init_attr.recv_cq = rctx->cq;
    qp_init_attr.qp_type = IBV_QPT_RC;
    qp_init_attr.cap.max_send_wr = 64;
    qp_init_attr.cap.max_recv_wr = RECV_BUFFER_COUNT;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;

    rctx->qp = ibv_create_qp(rctx->pd, &qp_init_attr);
    if (!rctx->qp) {
        std::cerr << "❌ Failed to create QP\n";
        ibv_destroy_cq(rctx->cq);
        delete rctx;
        return nullptr;
    }

    // Allocate and register receive buffers
    for (int i = 0; i < RECV_BUFFER_COUNT; i++) {
        char *buf = new char[BUFFER_SIZE]; // Max size
        ibv_mr *mr = ibv_reg_mr(rctx->pd, buf, BUFFER_SIZE, IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
        if (!mr) {
            std::cerr << "❌ Failed to register MR\n";
            // Cleanup handled by caller/destructor (simplified)
            return nullptr;
        }
        rctx->recv_buffers.push_back(buf);
        rctx->recv_mrs.push_back(mr);
    }

    // Allocate send buffer for control messages
    rctx->send_buffer = new char[sizeof(ControlMsg)];
    rctx->send_mr = ibv_reg_mr(rctx->pd, rctx->send_buffer, sizeof(ControlMsg), IBV_ACCESS_LOCAL_WRITE);

    return rctx;
}

void cleanup_rdma(RDMAContext *rctx) {
    if (!rctx) return;
    if (rctx->qp) ibv_destroy_qp(rctx->qp);
    if (rctx->cq) ibv_destroy_cq(rctx->cq);
    for (auto mr : rctx->recv_mrs) ibv_dereg_mr(mr);
    for (auto buf : rctx->recv_buffers) delete[] buf;
    if (rctx->send_mr) ibv_dereg_mr(rctx->send_mr);
    if (rctx->send_buffer) delete[] rctx->send_buffer;
    delete rctx;
}

int modify_qp_to_init(ibv_qp *qp) {
    ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_INIT;
    attr.pkey_index = 0;
    attr.port_num = 1;
    attr.qp_access_flags = IBV_ACCESS_REMOTE_WRITE | IBV_ACCESS_REMOTE_READ;
    return ibv_modify_qp(qp, &attr, IBV_QP_STATE | IBV_QP_PKEY_INDEX | IBV_QP_PORT | IBV_QP_ACCESS_FLAGS);
}

int modify_qp_to_rtr(ibv_qp *qp, ExchangeData *remote_data) {
    ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_RTR;
    attr.path_mtu = IBV_MTU_1024;
    attr.dest_qp_num = remote_data->qp_num;
    attr.rq_psn = 0;
    attr.max_dest_rd_atomic = 1;
    attr.min_rnr_timer = 12;
    attr.ah_attr.is_global = 1;
    attr.ah_attr.grh.dgid.global.subnet_prefix = ((uint64_t *)remote_data->gid)[0];
    attr.ah_attr.grh.dgid.global.interface_id = ((uint64_t *)remote_data->gid)[1];
    attr.ah_attr.grh.hop_limit = 255;
    attr.ah_attr.dlid = remote_data->lid;
    attr.ah_attr.port_num = 1;
    return ibv_modify_qp(qp, &attr, IBV_QP_STATE | IBV_QP_AV | IBV_QP_PATH_MTU | IBV_QP_DEST_QPN | IBV_QP_RQ_PSN | IBV_QP_MAX_DEST_RD_ATOMIC | IBV_QP_MIN_RNR_TIMER);
}

int modify_qp_to_rts(ibv_qp *qp) {
    ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_RTS;
    attr.sq_psn = 0;
    attr.timeout = 14;
    attr.retry_cnt = 7;
    attr.rnr_retry = 7;
    attr.max_rd_atomic = 1;
    return ibv_modify_qp(qp, &attr, IBV_QP_STATE | IBV_QP_TIMEOUT | IBV_QP_RETRY_CNT | IBV_QP_RNR_RETRY | IBV_QP_SQ_PSN | IBV_QP_MAX_QP_RD_ATOMIC);
}

void handle_client(int sockfd) {
    std::cout << "[Thread " << std::this_thread::get_id() << "] Handling new client\n";

    RDMAContext *rctx = init_client_rdma();
    if (!rctx) {
        close(sockfd);
        return;
    }

    // 1. Exchange RDMA Info
    ExchangeData local_data = {};
    ExchangeData remote_data = {};

    ibv_port_attr port_attr;
    ibv_query_port(rctx->ctx, 1, &port_attr);
    
    local_data.qp_num = rctx->qp->qp_num;
    local_data.lid = port_attr.lid;
    ibv_gid gid;
    ibv_query_gid(rctx->ctx, 1, 0, &gid);
    memcpy(local_data.gid, &gid, 16);

    if (write(sockfd, &local_data, sizeof(ExchangeData)) != sizeof(ExchangeData)) {
        std::cerr << "Failed to send local data\n";
        cleanup_rdma(rctx); close(sockfd); return;
    }
    if (read(sockfd, &remote_data, sizeof(ExchangeData)) != sizeof(ExchangeData)) {
        std::cerr << "Failed to read remote data\n";
        cleanup_rdma(rctx); close(sockfd); return;
    }

    // 2. Transition QP
    if (modify_qp_to_init(rctx->qp) || 
        modify_qp_to_rtr(rctx->qp, &remote_data) || 
        modify_qp_to_rts(rctx->qp)) {
        std::cerr << "Failed to transition QP\n";
        cleanup_rdma(rctx); close(sockfd); return;
    }

    // 3. Pre-post receives
    for (int i = 0; i < RECV_BUFFER_COUNT; i++) {
        ibv_sge sge = {};
        sge.addr = (uintptr_t)rctx->recv_buffers[i];
        sge.length = BUFFER_SIZE;
        sge.lkey = rctx->recv_mrs[i]->lkey;

        ibv_recv_wr wr = {};
        wr.wr_id = i;
        wr.sg_list = &sge;
        wr.num_sge = 1;
        ibv_recv_wr *bad_wr;
        ibv_post_recv(rctx->qp, &wr, &bad_wr);
    }

    // 4. Send READY signal via TCP
    ControlMsg ready_msg = {MSG_READY, 0};
    write(sockfd, &ready_msg, sizeof(ControlMsg));

    // 5. Receive Loop
    bool done = false;
    uint64_t total_bytes = 0;
    ibv_wc wc[16];

    while (!done) {
        int n = ibv_poll_cq(rctx->cq, 16, wc);
        if (n < 0) break;

        for (int i = 0; i < n; i++) {
            if (wc[i].status != IBV_WC_SUCCESS) {
                std::cerr << "WC Error: " << wc_status_to_string(wc[i].status) << "\n";
                done = true; break;
            }

            if (wc[i].opcode == IBV_WC_RECV) {
                // Check if it's a DONE message (heuristic: small size or specific content)
                // For simplicity, we'll rely on the client sending a specific DONE message 
                // or just closing the connection. 
                // Ideally, we check the content.
                // Let's assume the last message is MSG_DONE size if we were using RDMA Send for control.
                // But here we are just counting bytes.
                // The client will send a TCP "DONE" or just close socket.
                
                total_bytes += wc[i].byte_len;

                // Repost
                ibv_sge sge = {};
                sge.addr = (uintptr_t)rctx->recv_buffers[wc[i].wr_id];
                sge.length = BUFFER_SIZE;
                sge.lkey = rctx->recv_mrs[wc[i].wr_id]->lkey;
                ibv_recv_wr wr = {};
                wr.wr_id = wc[i].wr_id;
                wr.sg_list = &sge;
                wr.num_sge = 1;
                ibv_recv_wr *bad_wr;
                ibv_post_recv(rctx->qp, &wr, &bad_wr);
            }
        }
        
        // Check TCP for DONE signal (non-blocking check would be better, but for now blocking on read is fine if client sends it)
        // To keep it simple and high perf, we just poll RDMA. 
        // We can use a separate thread or non-blocking socket to check for DONE.
        // Or just rely on the client closing the connection to break the loop.
        
        // Check if socket is closed
        char buf[1];
        if (recv(sockfd, buf, 1, MSG_PEEK | MSG_DONTWAIT) == 0) {
             done = true;
        }
    }

    std::cout << "[Thread " << std::this_thread::get_id() << "] Finished. Total bytes: " << total_bytes << "\n";
    cleanup_rdma(rctx);
    close(sockfd);
}

int main() {
    if (!init_global_rdma()) return 1;

    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) return 1;

    int opt = 1;
    setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in serv_addr = {};
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_addr.s_addr = INADDR_ANY;
    serv_addr.sin_port = htons(TCP_PORT);

    if (bind(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        std::cerr << "Bind failed\n";
        return 1;
    }

    listen(sockfd, 5);
    std::cout << "Server listening on port " << TCP_PORT << "\n";

    while (true) {
        struct sockaddr_in cli_addr;
        socklen_t clilen = sizeof(cli_addr);
        int newsockfd = accept(sockfd, (struct sockaddr *)&cli_addr, &clilen);
        if (newsockfd < 0) continue;

        std::thread(handle_client, newsockfd).detach();
    }

    return 0;
}
