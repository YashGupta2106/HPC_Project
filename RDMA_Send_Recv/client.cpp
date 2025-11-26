#include "common.h"
#include <iomanip>

struct RDMAContext {
    ibv_context *ctx;
    ibv_pd *pd;
    ibv_cq *cq;
    ibv_qp *qp;
    ibv_mr *send_mr;
    char *send_buffer;
};

void cleanup_rdma(RDMAContext *rctx) {
    if (!rctx) return;
    if (rctx->qp) ibv_destroy_qp(rctx->qp);
    if (rctx->cq) ibv_destroy_cq(rctx->cq);
    if (rctx->send_mr) ibv_dereg_mr(rctx->send_mr);
    if (rctx->send_buffer) delete[] rctx->send_buffer;
    if (rctx->pd) ibv_dealloc_pd(rctx->pd);
    if (rctx->ctx) ibv_close_device(rctx->ctx);
    delete rctx;
}

RDMAContext* init_rdma(uint32_t chunk_size, uint32_t window_size) {
    RDMAContext *rctx = new RDMAContext();
    
    int num_devices;
    ibv_device **dev_list = ibv_get_device_list(&num_devices);
    if (!dev_list || num_devices == 0) {
        std::cerr << "❌ Failed to get RDMA devices\n";
        return nullptr;
    }

    rctx->ctx = ibv_open_device(dev_list[0]);
    if (!rctx->ctx) {
        std::cerr << "❌ Failed to open RDMA device\n";
        ibv_free_device_list(dev_list);
        return nullptr;
    }
    ibv_free_device_list(dev_list);

    rctx->pd = ibv_alloc_pd(rctx->ctx);
    if (!rctx->pd) {
        std::cerr << "❌ Failed to allocate PD\n";
        return nullptr;
    }

    rctx->send_buffer = new char[chunk_size];
    memset(rctx->send_buffer, 'A', chunk_size); // Fill with dummy data
    rctx->send_mr = ibv_reg_mr(rctx->pd, rctx->send_buffer, chunk_size, IBV_ACCESS_LOCAL_WRITE);
    if (!rctx->send_mr) {
        std::cerr << "❌ Failed to register MR\n";
        return nullptr;
    }

    rctx->cq = ibv_create_cq(rctx->ctx, window_size * 2, nullptr, nullptr, 0);
    if (!rctx->cq) {
        std::cerr << "❌ Failed to create CQ\n";
        return nullptr;
    }

    ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = rctx->cq;
    qp_init_attr.recv_cq = rctx->cq;
    qp_init_attr.qp_type = IBV_QPT_RC;
    qp_init_attr.cap.max_send_wr = window_size * 2;
    qp_init_attr.cap.max_recv_wr = 1;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;

    rctx->qp = ibv_create_qp(rctx->pd, &qp_init_attr);
    if (!rctx->qp) {
        std::cerr << "❌ Failed to create QP\n";
        return nullptr;
    }

    return rctx;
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

int main(int argc, char *argv[]) {
    if (argc < 5) {
        std::cerr << "Usage: " << argv[0] << " <Target IP> <Total Size> <Chunk Size> <Window Size>\n";
        return 1;
    }

    std::string server_ip = argv[1];
    uint64_t total_size = std::stoull(argv[2]);
    uint32_t chunk_size = std::stoul(argv[3]);
    uint32_t window_size = std::stoul(argv[4]);

    // Initialize RDMA
    RDMAContext *rctx = init_rdma(chunk_size, window_size);
    if (!rctx) return 1;

    // Connect to server
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in serv_addr = {};
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons(TCP_PORT);
    inet_pton(AF_INET, server_ip.c_str(), &serv_addr.sin_addr);

    int retries = 0;
    while (connect(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        if (retries++ > 5) {
            std::cerr << "❌ Failed to connect to server\n";
            return 1;
        }
        sleep(1);
    }

    // Exchange Data
    ExchangeData local_data = {};
    ExchangeData remote_data = {};

    ibv_port_attr port_attr;
    ibv_query_port(rctx->ctx, 1, &port_attr);
    local_data.qp_num = rctx->qp->qp_num;
    local_data.lid = port_attr.lid;
    ibv_gid gid;
    ibv_query_gid(rctx->ctx, 1, 0, &gid);
    memcpy(local_data.gid, &gid, 16);

    read(sockfd, &remote_data, sizeof(ExchangeData));
    write(sockfd, &local_data, sizeof(ExchangeData));

    // Transition QP
    if (modify_qp_to_init(rctx->qp) || 
        modify_qp_to_rtr(rctx->qp, &remote_data) || 
        modify_qp_to_rts(rctx->qp)) {
        std::cerr << "❌ Failed to transition QP\n";
        return 1;
    }

    // Wait for READY
    ControlMsg msg;
    read(sockfd, &msg, sizeof(ControlMsg));
    if (msg.type != MSG_READY) {
        std::cerr << "❌ Server not ready\n";
        return 1;
    }

    // Benchmark Loop
    uint64_t bytes_sent = 0;
    int inflight = 0;
    ibv_wc wc[16];
    
    auto start_time = std::chrono::high_resolution_clock::now();

    while (bytes_sent < total_size) {
        // Post sends while window is open
        while (inflight < window_size && bytes_sent < total_size) {
            ibv_sge sge = {};
            sge.addr = (uintptr_t)rctx->send_buffer;
            sge.length = chunk_size;
            sge.lkey = rctx->send_mr->lkey;

            ibv_send_wr wr = {};
            wr.wr_id = bytes_sent;
            wr.opcode = IBV_WR_SEND;
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.send_flags = IBV_SEND_SIGNALED;

            ibv_send_wr *bad_wr;
            if (ibv_post_send(rctx->qp, &wr, &bad_wr)) {
                std::cerr << "❌ Failed to post send\n";
                return 1;
            }

            bytes_sent += chunk_size;
            inflight++;
        }

        // Poll completions
        int n = ibv_poll_cq(rctx->cq, 16, wc);
        if (n > 0) {
            for (int i = 0; i < n; i++) {
                if (wc[i].status != IBV_WC_SUCCESS) {
                    std::cerr << "❌ Send failed: " << wc_status_to_string(wc[i].status) << "\n";
                    return 1;
                }
                inflight--;
            }
        }
    }

    // Wait for remaining
    while (inflight > 0) {
        int n = ibv_poll_cq(rctx->cq, 16, wc);
        if (n > 0) inflight -= n;
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    double duration_sec = std::chrono::duration<double>(end_time - start_time).count();
    double total_mb = (double)total_size / (1024 * 1024);
    double throughput_mbps = total_mb / duration_sec;

    // Output JSON
    std::cout << "{\"throughput_mbps\": " << std::fixed << std::setprecision(2) << throughput_mbps 
              << ", \"time_sec\": " << duration_sec << "}\n";

    // Cleanup
    close(sockfd);
    cleanup_rdma(rctx);
    return 0;
}
