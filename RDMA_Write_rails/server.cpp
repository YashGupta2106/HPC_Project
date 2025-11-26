#include "common.h"

// Function to handle a single client connection
void handle_client(int conn_fd, struct ibv_context *ctx, struct ibv_pd *pd) {
    // 1. Receive Benchmark Metadata
    BenchmarkMetadata meta;
    if (read(conn_fd, &meta, sizeof(meta)) != sizeof(meta)) {
        perror("Failed to read metadata");
        close(conn_fd);
        return;
    }
    
    // 2. Allocate Memory
    std::vector<char> buffer(meta.total_size);
    
    // 3. Setup RDMA Resources for this connection
    struct ibv_cq *cq = ibv_create_cq(ctx, CQ_DEPTH, nullptr, nullptr, 0);
    if (!cq) {
        perror("ibv_create_cq failed");
        close(conn_fd);
        return;
    }

    struct ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = cq;
    qp_init_attr.recv_cq = cq;
    qp_init_attr.cap.max_send_wr = CQ_DEPTH;
    qp_init_attr.cap.max_recv_wr = CQ_DEPTH;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;
    qp_init_attr.qp_type = IBV_QPT_RC;

    struct ibv_qp *qp = ibv_create_qp(pd, &qp_init_attr);
    if (!qp) {
        perror("ibv_create_qp failed");
        ibv_destroy_cq(cq);
        close(conn_fd);
        return;
    }

    // 4. Register Memory
    struct ibv_mr *mr = ibv_reg_mr(pd, buffer.data(), meta.total_size, IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
    if (!mr) {
        perror("ibv_reg_mr failed");
        ibv_destroy_qp(qp);
        ibv_destroy_cq(cq);
        close(conn_fd);
        return;
    }

    // 5. Exchange QP Info
    QPInfo local_info;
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

    QPInfo remote_info;
    if (read(conn_fd, &remote_info, sizeof(QPInfo)) != sizeof(QPInfo)) {
        perror("Failed to read remote QP info");
        goto cleanup;
    }
    
    if (write(conn_fd, &local_info, sizeof(QPInfo)) != sizeof(QPInfo)) {
        perror("Failed to write local QP info");
        goto cleanup;
    }

    // 6. Connect QP
    {
        struct ibv_qp_attr attr = {};
        attr.qp_state = IBV_QPS_INIT;
        attr.pkey_index = 0;
        attr.port_num = IB_PORT;
        attr.qp_access_flags = IBV_ACCESS_REMOTE_WRITE | IBV_ACCESS_LOCAL_WRITE;
        if (ibv_modify_qp(qp, &attr, IBV_QP_STATE | IBV_QP_PKEY_INDEX | IBV_QP_PORT | IBV_QP_ACCESS_FLAGS)) {
            perror("Failed to modify QP to INIT");
            goto cleanup;
        }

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
            IBV_QP_RQ_PSN | IBV_QP_MAX_DEST_RD_ATOMIC | IBV_QP_MIN_RNR_TIMER)) {
            perror("Failed to modify QP to RTR");
            goto cleanup;
        }

        memset(&attr, 0, sizeof(attr));
        attr.qp_state = IBV_QPS_RTS;
        attr.timeout = 14;
        attr.retry_cnt = 7;
        attr.rnr_retry = 7;
        attr.sq_psn = local_info.psn;
        attr.max_rd_atomic = 1;

        if (ibv_modify_qp(qp, &attr, IBV_QP_STATE | IBV_QP_TIMEOUT | IBV_QP_RETRY_CNT |
            IBV_QP_RNR_RETRY | IBV_QP_SQ_PSN | IBV_QP_MAX_QP_RD_ATOMIC)) {
            perror("Failed to modify QP to RTS");
            goto cleanup;
        }
    }

    // 7. Wait for Completion
    char done;
    read(conn_fd, &done, 1); // Block until sender says done

cleanup:
    ibv_dereg_mr(mr);
    ibv_destroy_qp(qp);
    ibv_destroy_cq(cq);
    close(conn_fd);
}

int main() {
    srand48(getpid() * time(NULL));

    // 1. Setup IB Device (Global)
    int num_devices;
    struct ibv_device **dev_list = ibv_get_device_list(&num_devices);
    if (!dev_list) die("ibv_get_device_list failed");

    struct ibv_context *ctx = ibv_open_device(dev_list[0]); // Use first device
    if (!ctx) die("ibv_open_device failed");

    struct ibv_pd *pd = ibv_alloc_pd(ctx);
    if (!pd) die("ibv_alloc_pd failed");

    ibv_free_device_list(dev_list);

    // 2. TCP Listen
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in serv_addr;
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_addr.s_addr = INADDR_ANY;
    serv_addr.sin_port = htons(TCP_PORT);

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    if (bind(listen_fd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0)
        die("Bind failed");

    listen(listen_fd, 10);
    printf("Server listening on port %d...\n", TCP_PORT);

    while (true) {
        int conn_fd = accept(listen_fd, nullptr, nullptr);
        if (conn_fd < 0) {
            perror("Accept failed");
            continue;
        }
        // Spawn thread for new client
        std::thread(handle_client, conn_fd, ctx, pd).detach();
    }

    return 0;
}
