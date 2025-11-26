#include "m6_common.h"
#include "compress.h"

struct IBContext {
    struct ibv_context *ctx;
    struct ibv_pd *pd;
    struct ibv_mr *mr;
    struct ibv_cq *cq;
    struct ibv_qp *qp;
    struct ibv_port_attr port_attr;
    QPInfo local_info;
    QPInfo remote_info;
};

std::vector<IBContext> rails;

void setup_rail(IBContext &rail, int port) {
    rail.pd = ibv_alloc_pd(rail.ctx);
    if (!rail.pd) die("ibv_alloc_pd failed");

    rail.cq = ibv_create_cq(rail.ctx, CQ_DEPTH, nullptr, nullptr, 0);
    if (!rail.cq) die("ibv_create_cq failed");

    struct ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = rail.cq;
    qp_init_attr.recv_cq = rail.cq;
    qp_init_attr.cap.max_send_wr = CQ_DEPTH;
    qp_init_attr.cap.max_recv_wr = CQ_DEPTH;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;
    qp_init_attr.qp_type = IBV_QPT_RC;

    rail.qp = ibv_create_qp(rail.pd, &qp_init_attr);
    if (!rail.qp) die("ibv_create_qp failed");

    ibv_query_port(rail.ctx, port, &rail.port_attr);

    rail.local_info.lid = rail.port_attr.lid;
    rail.local_info.qp_num = rail.qp->qp_num;
    rail.local_info.psn = lrand48() & 0xffffff;

    // GID for RoCE
    if (ibv_query_gid(rail.ctx, port, 0, &rail.local_info.gid)) {
        fprintf(stderr, "Warning: ibv_query_gid failed, assuming IB\n");
        memset(&rail.local_info.gid, 0, sizeof(rail.local_info.gid));
    }
}

void connect_qp(IBContext &rail) {
    struct ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_INIT;
    attr.pkey_index = 0;
    attr.port_num = IB_PORT;
    attr.qp_access_flags = IBV_ACCESS_REMOTE_WRITE | IBV_ACCESS_LOCAL_WRITE;

    if (ibv_modify_qp(rail.qp, &attr,
        IBV_QP_STATE | IBV_QP_PKEY_INDEX | IBV_QP_PORT | IBV_QP_ACCESS_FLAGS))
        die("Failed to modify QP to INIT");

    memset(&attr, 0, sizeof(attr));
    attr.qp_state = IBV_QPS_RTR;
    attr.path_mtu = IBV_MTU_1024;
    attr.dest_qp_num = rail.remote_info.qp_num;
    attr.rq_psn = rail.remote_info.psn;
    attr.max_dest_rd_atomic = 1;
    attr.min_rnr_timer = 12;
    attr.ah_attr.is_global = 0;
    attr.ah_attr.dlid = rail.remote_info.lid;
    attr.ah_attr.sl = 0;
    attr.ah_attr.src_path_bits = 0;
    attr.ah_attr.port_num = IB_PORT;

    if (rail.remote_info.lid == 0) {
        attr.ah_attr.is_global = 1;
        attr.ah_attr.grh.dgid = rail.remote_info.gid;
        attr.ah_attr.grh.sgid_index = 0;
        attr.ah_attr.grh.hop_limit = 1;
    }

    if (ibv_modify_qp(rail.qp, &attr,
        IBV_QP_STATE | IBV_QP_AV | IBV_QP_PATH_MTU | IBV_QP_DEST_QPN |
        IBV_QP_RQ_PSN | IBV_QP_MAX_DEST_RD_ATOMIC | IBV_QP_MIN_RNR_TIMER))
        die("Failed to modify QP to RTR");

    memset(&attr, 0, sizeof(attr));
    attr.qp_state = IBV_QPS_RTS;
    attr.timeout = 14;
    attr.retry_cnt = 7;
    attr.rnr_retry = 7;
    attr.sq_psn = rail.local_info.psn;
    attr.max_rd_atomic = 1;

    if (ibv_modify_qp(rail.qp, &attr,
        IBV_QP_STATE | IBV_QP_TIMEOUT | IBV_QP_RETRY_CNT |
        IBV_QP_RNR_RETRY | IBV_QP_SQ_PSN | IBV_QP_MAX_QP_RD_ATOMIC))
        die("Failed to modify QP to RTS");
}

int main() {
    srand48(getpid() * time(NULL));

    // 1. TCP Listen
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in serv_addr;
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_addr.s_addr = INADDR_ANY;
    serv_addr.sin_port = htons(TCP_PORT);

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    if (bind(listen_fd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0)
        die("Bind failed");

    listen(listen_fd, 1);
    printf("Waiting for Sender...\n");

    int conn_fd = accept(listen_fd, nullptr, nullptr);
    if (conn_fd < 0) die("Accept failed");

    // 2. Receive Metadata
    FileMetadata meta;
    read(conn_fd, &meta, sizeof(meta));
    printf("Receiving file: %s\n", meta.filename);
    printf("Expecting %lu bytes (Compressed: %lu bytes, Chunks: %d)\n", 
           meta.original_size, meta.compressed_size, meta.num_chunks);

    // 3. Allocate Buffer
    std::vector<char> compressed_buffer(meta.compressed_size);

    // 4. Setup RDMA Rails
    int num_devices;
    struct ibv_device **dev_list = ibv_get_device_list(&num_devices);
    if (!dev_list) die("ibv_get_device_list failed");

    int num_rails;
    read(conn_fd, &num_rails, sizeof(num_rails));
    printf("Using %d rails\n", num_rails);

    for (int i = 0; i < num_rails; ++i) {
        IBContext rail;
        rail.ctx = ibv_open_device(dev_list[i % num_devices]); 
        if (!rail.ctx) die("ibv_open_device failed");
        setup_rail(rail, IB_PORT);
        rails.push_back(rail);
    }
    ibv_free_device_list(dev_list);

    // Register Memory
    for (auto &rail : rails) {
        rail.mr = ibv_reg_mr(rail.pd, compressed_buffer.data(), compressed_buffer.size(), 
                             IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
        if (!rail.mr) die("ibv_reg_mr failed");
        rail.local_info.rkey = rail.mr->rkey;
        rail.local_info.addr = (uint64_t)compressed_buffer.data();
    }

    // 5. Exchange QP Info
    for (auto &rail : rails) {
        read(conn_fd, &rail.remote_info, sizeof(QPInfo));
        write(conn_fd, &rail.local_info, sizeof(QPInfo));
        connect_qp(rail);
    }

    printf("RDMA Connection Established. Waiting for data...\n");

    // 6. Wait for Completion
    char done;
    read(conn_fd, &done, 1); // Block until sender says done

    printf("Transfer Complete. Decompressing...\n");

    // 7. Decompress and Verify
    try {
        double t_start = get_time();
        std::vector<char> original_data = decompress_data(compressed_buffer.data(), 
                                                          compressed_buffer.size(), 
                                                          meta.original_size);
        double t_end = get_time();
        printf("Decompression Time: %.4fs\n", t_end - t_start);

        // Write to file
        std::string out_filename = "received_";
        out_filename += meta.filename;
        
        FILE *fp = fopen(out_filename.c_str(), "wb");
        if (fp) {
            fwrite(original_data.data(), 1, original_data.size(), fp);
            fclose(fp);
            printf("SUCCESS: Saved received data to '%s'\n", out_filename.c_str());
        } else {
            printf("FAILURE: Failed to save output file.\n");
        }

    } catch (const std::exception &e) {
        printf("Error: %s\n", e.what());
    }

    close(conn_fd);
    close(listen_fd);
    return 0;
}
