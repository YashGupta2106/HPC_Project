#include "common.h"
#include <iomanip>

int main(int argc, char *argv[]) {
    if (argc != 5) {
        fprintf(stderr, "Usage: %s <Target IP> <Total Size> <Chunk Size> <Window Size>\n", argv[0]);
        return 1;
    }

    const char* server_ip = argv[1];
    size_t total_size = std::stoull(argv[2]);
    size_t chunk_size = std::stoull(argv[3]);
    int window_size = std::stoi(argv[4]);

    srand48(getpid() * time(NULL));

    // 1. Allocate Memory (Source)
    std::vector<char> buffer(total_size);
    // Fill with dummy data
    for (size_t i = 0; i < total_size; i += 4096) {
        buffer[i] = 'a';
    }

    // 2. Setup IB Device
    int num_devices;
    struct ibv_device **dev_list = ibv_get_device_list(&num_devices);
    if (!dev_list) die("ibv_get_device_list failed");

    struct ibv_context *ctx = ibv_open_device(dev_list[0]);
    if (!ctx) die("ibv_open_device failed");

    struct ibv_pd *pd = ibv_alloc_pd(ctx);
    if (!pd) die("ibv_alloc_pd failed");
    
    struct ibv_cq *cq = ibv_create_cq(ctx, CQ_DEPTH, nullptr, nullptr, 0);
    if (!cq) die("ibv_create_cq failed");

    struct ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = cq;
    qp_init_attr.recv_cq = cq;
    qp_init_attr.cap.max_send_wr = CQ_DEPTH;
    qp_init_attr.cap.max_recv_wr = CQ_DEPTH;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;
    qp_init_attr.qp_type = IBV_QPT_RC;

    struct ibv_qp *qp = ibv_create_qp(pd, &qp_init_attr);
    if (!qp) die("ibv_create_qp failed");

    ibv_free_device_list(dev_list);

    // 3. Register Memory
    struct ibv_mr *mr = ibv_reg_mr(pd, buffer.data(), total_size, IBV_ACCESS_LOCAL_WRITE);
    if (!mr) die("ibv_reg_mr failed");

    // 4. Connect TCP
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in serv_addr;
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons(TCP_PORT);
    inet_pton(AF_INET, server_ip, &serv_addr.sin_addr);

    if (connect(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0)
        die("TCP connect failed");

    // 5. Send Metadata
    BenchmarkMetadata meta;
    meta.total_size = total_size;
    meta.chunk_size = chunk_size;
    meta.window_size = window_size;
    
    if (write(sockfd, &meta, sizeof(meta)) != sizeof(meta))
        die("Failed to send metadata");

    // 6. Exchange QP Info
    QPInfo local_info, remote_info;
    struct ibv_port_attr port_attr;
    ibv_query_port(ctx, IB_PORT, &port_attr);

    local_info.lid = port_attr.lid;
    local_info.qp_num = qp->qp_num;
    local_info.psn = lrand48() & 0xffffff;
    local_info.rkey = mr->rkey;
    local_info.addr = (uint64_t)buffer.data();

    if (ibv_query_gid(ctx, IB_PORT, 0, &local_info.gid)) {
        memset(&local_info.gid, 0, sizeof(local_info.gid));
    }

    if (write(sockfd, &local_info, sizeof(QPInfo)) != sizeof(QPInfo))
        die("Failed to send QP info");
    
    if (read(sockfd, &remote_info, sizeof(QPInfo)) != sizeof(QPInfo))
        die("Failed to read remote QP info");

    // 7. Connect QP
    {
        struct ibv_qp_attr attr = {};
        attr.qp_state = IBV_QPS_INIT;
        attr.pkey_index = 0;
        attr.port_num = IB_PORT;
        attr.qp_access_flags = IBV_ACCESS_REMOTE_WRITE | IBV_ACCESS_LOCAL_WRITE;
        if (ibv_modify_qp(qp, &attr, IBV_QP_STATE | IBV_QP_PKEY_INDEX | IBV_QP_PORT | IBV_QP_ACCESS_FLAGS))
            die("Failed to modify QP to INIT");

        memset(&attr, 0, sizeof(attr));
        attr.qp_state = IBV_QPS_RTR;
        attr.path_mtu = IBV_MTU_1024;
        attr.dest_qp_num = remote_info.qp_num;
        attr.rq_psn = remote_info.psn;
        attr.max_dest_rd_atomic = 1;
        attr.min_rnr_timer = 12;
        attr.ah_attr.is_global = 0;
        attr.ah_attr.dlid = remote_info.lid;
        attr.ah_attr.sl = 0;
        attr.ah_attr.src_path_bits = 0;
        attr.ah_attr.port_num = IB_PORT;

        if (remote_info.lid == 0) {
            attr.ah_attr.is_global = 1;
            attr.ah_attr.grh.dgid = remote_info.gid;
            attr.ah_attr.grh.sgid_index = 0;
            attr.ah_attr.grh.hop_limit = 1;
        }

        if (ibv_modify_qp(qp, &attr, IBV_QP_STATE | IBV_QP_AV | IBV_QP_PATH_MTU | IBV_QP_DEST_QPN |
            IBV_QP_RQ_PSN | IBV_QP_MAX_DEST_RD_ATOMIC | IBV_QP_MIN_RNR_TIMER))
            die("Failed to modify QP to RTR");

        memset(&attr, 0, sizeof(attr));
        attr.qp_state = IBV_QPS_RTS;
        attr.timeout = 14;
        attr.retry_cnt = 7;
        attr.rnr_retry = 7;
        attr.sq_psn = local_info.psn;
        attr.max_rd_atomic = 1;

        if (ibv_modify_qp(qp, &attr, IBV_QP_STATE | IBV_QP_TIMEOUT | IBV_QP_RETRY_CNT |
            IBV_QP_RNR_RETRY | IBV_QP_SQ_PSN | IBV_QP_MAX_QP_RD_ATOMIC))
            die("Failed to modify QP to RTS");
    }

    // 8. Benchmark Loop
    size_t offset = 0;
    int active_sends = 0;
    int chunk_idx = 0;

    double t_start = get_time();

    while (offset < total_size) {
        // Flow control
        while (active_sends >= window_size) {
            struct ibv_wc wc;
            while (ibv_poll_cq(cq, 1, &wc) > 0) {
                if (wc.status != IBV_WC_SUCCESS) die("RDMA Write failed");
                active_sends--;
            }
        }

        size_t len = std::min(chunk_size, total_size - offset);

        struct ibv_sge sge;
        sge.addr = (uint64_t)buffer.data() + offset;
        sge.length = len;
        sge.lkey = mr->lkey;

        struct ibv_send_wr wr, *bad_wr;
        memset(&wr, 0, sizeof(wr));
        wr.wr_id = chunk_idx;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = remote_info.addr + offset;
        wr.wr.rdma.rkey = remote_info.rkey;

        if (ibv_post_send(qp, &wr, &bad_wr))
            die("ibv_post_send failed");
        
        active_sends++;
        offset += len;
        chunk_idx++;

        // Opportunistic polling
        struct ibv_wc wc;
        if (ibv_poll_cq(cq, 1, &wc) > 0) {
            if (wc.status != IBV_WC_SUCCESS) die("RDMA Write failed");
            active_sends--;
        }
    }

    // Wait for remaining completions
    while (active_sends > 0) {
        struct ibv_wc wc;
        if (ibv_poll_cq(cq, 1, &wc) > 0) {
            if (wc.status != IBV_WC_SUCCESS) die("RDMA Write failed");
            active_sends--;
        }
    }

    double t_end = get_time();
    double duration = t_end - t_start;
    double throughput_mbps = (double)total_size / (1024.0 * 1024.0) / duration;

    // Send completion signal
    char done = 1;
    write(sockfd, &done, 1);

    // Output JSON
    std::cout << "{\"throughput_mbps\": " << throughput_mbps << ", \"time_sec\": " << duration << "}" << std::endl;

    close(sockfd);
    ibv_dereg_mr(mr);
    ibv_destroy_qp(qp);
    ibv_destroy_cq(cq);
    ibv_dealloc_pd(pd);
    ibv_close_device(ctx);

    return 0;
}
