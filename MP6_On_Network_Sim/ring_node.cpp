#include "m6_common.h"
#include "compress.h"
#include <fstream>
#include <vector>
#include <string>

// RDMA context for receiving (from predecessor)
struct RecvContext {
    struct ibv_context *ctx;
    struct ibv_pd *pd;
    struct ibv_mr *mr;
    struct ibv_cq *cq;
    struct ibv_qp *qp;
    struct ibv_port_attr port_attr;
    QPInfo local_info;
    QPInfo remote_info;
};

// RDMA context for sending (to successor)
struct SendContext {
    struct ibv_context *ctx;
    struct ibv_pd *pd;
    struct ibv_mr *mr;
    struct ibv_cq *cq;
    struct ibv_qp *qp;
    struct ibv_port_attr port_attr;
    QPInfo local_info;
    QPInfo remote_info;
};

std::vector<RecvContext> recv_rails;
std::vector<SendContext> send_rails;

void setup_recv_rail(RecvContext &rail) {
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

    ibv_query_port(rail.ctx, IB_PORT, &rail.port_attr);
    rail.local_info.lid = rail.port_attr.lid;
    rail.local_info.qp_num = rail.qp->qp_num;
    rail.local_info.psn = lrand48() & 0xffffff;

    if (ibv_query_gid(rail.ctx, IB_PORT, 0, &rail.local_info.gid)) {
        fprintf(stderr, "Warning: ibv_query_gid failed\n");
        memset(&rail.local_info.gid, 0, sizeof(rail.local_info.gid));
    }
}

void setup_send_rail(SendContext &rail) {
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

    ibv_query_port(rail.ctx, IB_PORT, &rail.port_attr);
    rail.local_info.lid = rail.port_attr.lid;
    rail.local_info.qp_num = rail.qp->qp_num;
    rail.local_info.psn = lrand48() & 0xffffff;

    if (ibv_query_gid(rail.ctx, IB_PORT, 0, &rail.local_info.gid)) {
        fprintf(stderr, "Warning: ibv_query_gid failed\n");
        memset(&rail.local_info.gid, 0, sizeof(rail.local_info.gid));
    }
}

void connect_recv_qp(RecvContext &rail) {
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

void connect_send_qp(SendContext &rail) {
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

int main(int argc, char *argv[]) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <node_id> <successor_ip|LAST> [input_file]\n", argv[0]);
        fprintf(stderr, "  node_id: Integer identifier for this node\n");
        fprintf(stderr, "  successor_ip: IP of next node in ring, or 'LAST' if this is the last node\n");
        fprintf(stderr, "  input_file: Required only for node_id=1 (first node)\n");
        return 1;
    }

    int node_id = atoi(argv[1]);
    std::string successor_ip = argv[2];
    bool is_last = (successor_ip == "LAST");
    bool is_first = (node_id == 1);

    srand48(getpid() * time(NULL));
    printf("Ring Node %d starting%s%s\n", 
           node_id, 
           is_first ? " (FIRST)" : "", 
           is_last ? " (LAST)" : "");

    std::vector<char> ring_buffer;
    FileMetadata meta;

    // ============ RECEIVER MODE (if NOT first node) ============
    if (!is_first) {
        printf("Setting up receiver (waiting for predecessor)...\n");
        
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
        printf("Waiting for predecessor connection...\n");

        int conn_fd = accept(listen_fd, nullptr, nullptr);
        if (conn_fd < 0) die("Accept failed");
        printf("Predecessor connected.\n");

        // Receive metadata
        read(conn_fd, &meta, sizeof(meta));
        printf("Receiving: %s (%lu bytes compressed)\n", meta.filename, meta.compressed_size);

        // Allocate buffer
        ring_buffer.resize(meta.compressed_size);

        // Setup RDMA for receiving
        int num_devices;
        struct ibv_device **dev_list = ibv_get_device_list(&num_devices);
        if (!dev_list) die("ibv_get_device_list failed");

        int num_rails;
        read(conn_fd, &num_rails, sizeof(num_rails));
        printf("Using %d rails for receiving\n", num_rails);

        for (int i = 0; i < num_rails; ++i) {
            RecvContext rail;
            rail.ctx = ibv_open_device(dev_list[i % num_devices]);
            if (!rail.ctx) die("ibv_open_device failed");
            
            setup_recv_rail(rail);
            
            rail.mr = ibv_reg_mr(rail.pd, ring_buffer.data(), ring_buffer.size(),
                                IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
            if (!rail.mr) die("ibv_reg_mr failed");
            rail.local_info.rkey = rail.mr->rkey;
            rail.local_info.addr = (uint64_t)ring_buffer.data();

            read(conn_fd, &rail.remote_info, sizeof(QPInfo));
            write(conn_fd, &rail.local_info, sizeof(QPInfo));
            connect_recv_qp(rail);

            recv_rails.push_back(rail);
        }
        ibv_free_device_list(dev_list);

        printf("RDMA receive connection established. Waiting for data...\n");

        // Wait for completion signal
        char done;
        read(conn_fd, &done, 1);
        printf("Data received from predecessor.\n");
        close(conn_fd);
        close(listen_fd);
    }
    // ============ SENDER MODE (if first node - load file) ============
    else {
        if (argc < 4) {
            fprintf(stderr, "Error: First node requires input_file argument\n");
            fprintf(stderr, "Usage: %s 1 <successor_ip> <input_file>\n", argv[0]);
            return 1;
        }

        const char* filename = argv[3];
        printf("Loading input file: %s\n", filename);

        std::ifstream file(filename, std::ios::binary | std::ios::ate);
        if (!file) die("Cannot open input file");
        
        size_t file_size = file.tellg();
        file.seekg(0, std::ios::beg);
        
        std::vector<char> file_data(file_size);
        if (!file.read(file_data.data(), file_size)) die("Cannot read input file");
        
        printf("Original Size: %lu bytes\n", file_size);

        double t_start = get_time();
        ring_buffer = compress_data(file_data.data(), file_size);
        double t_comp = get_time();
        printf("Compressed Size: %lu bytes (Ratio: %.2f), Time: %.4fs\n", 
               ring_buffer.size(), (double)file_size/ring_buffer.size(), t_comp - t_start);

        meta.original_size = file_size;
        meta.compressed_size = ring_buffer.size();
        meta.num_chunks = (ring_buffer.size() + MAX_CHUNK_SIZE - 1) / MAX_CHUNK_SIZE;
        strncpy(meta.filename, filename, 255);
        meta.filename[255] = '\0';
    }

    // ============ FORWARD TO SUCCESSOR (if NOT last node) ============
    if (!is_last) {
        printf("Connecting to successor at %s...\n", successor_ip.c_str());

        int send_sockfd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in serv_addr;
        serv_addr.sin_family = AF_INET;
        serv_addr.sin_port = htons(TCP_PORT);
        inet_pton(AF_INET, successor_ip.c_str(), &serv_addr.sin_addr);

        if (connect(send_sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0)
            die("Failed to connect to successor");
        
        printf("Connected to successor.\n");

        // Send metadata
        write(send_sockfd, &meta, sizeof(meta));

        // Setup RDMA for sending
        int num_devices;
        struct ibv_device **dev_list = ibv_get_device_list(&num_devices);
        if (!dev_list) die("ibv_get_device_list failed");

        int rails_to_use = std::min(MAX_RAILS, num_devices);
        int num_rails = rails_to_use;
        write(send_sockfd, &num_rails, sizeof(num_rails));

        for (int i = 0; i < num_rails; ++i) {
            SendContext rail;
            rail.ctx = ibv_open_device(dev_list[i]);
            if (!rail.ctx) die("ibv_open_device failed");
            
            setup_send_rail(rail);
            
            rail.mr = ibv_reg_mr(rail.pd, ring_buffer.data(), ring_buffer.size(),
                                IBV_ACCESS_LOCAL_WRITE);
            if (!rail.mr) die("ibv_reg_mr failed");
            rail.local_info.rkey = rail.mr->rkey;
            rail.local_info.addr = (uint64_t)ring_buffer.data();

            write(send_sockfd, &rail.local_info, sizeof(QPInfo));
            read(send_sockfd, &rail.remote_info, sizeof(QPInfo));
            connect_send_qp(rail);

            send_rails.push_back(rail);
        }
        ibv_free_device_list(dev_list);

        printf("RDMA send connection established. Forwarding data...\n");

        // Send data chunks
        size_t offset = 0;
        int chunk_idx = 0;
        int active_sends = 0;

        double t_send_start = get_time();

        while (offset < ring_buffer.size()) {
            // Flow control
            while (active_sends >= (CQ_DEPTH - 1)) {
                for (auto &rail : send_rails) {
                    struct ibv_wc wc;
                    while (ibv_poll_cq(rail.cq, 1, &wc) > 0) {
                        if (wc.status != IBV_WC_SUCCESS) {
                            fprintf(stderr, "RDMA Write failed: %s\n", ibv_wc_status_str(wc.status));
                            die("RDMA Write failed");
                        }
                        active_sends--;
                    }
                }
            }

            size_t len = std::min((size_t)MAX_CHUNK_SIZE, ring_buffer.size() - offset);
            int rail_idx = chunk_idx % send_rails.size();
            SendContext &rail = send_rails[rail_idx];

            struct ibv_sge sge;
            sge.addr = (uint64_t)ring_buffer.data() + offset;
            sge.length = len;
            sge.lkey = rail.mr->lkey;

            struct ibv_send_wr wr, *bad_wr;
            memset(&wr, 0, sizeof(wr));
            wr.wr_id = chunk_idx;
            wr.opcode = IBV_WR_RDMA_WRITE;
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = rail.remote_info.addr + offset;
            wr.wr.rdma.rkey = rail.remote_info.rkey;

            if (ibv_post_send(rail.qp, &wr, &bad_wr))
                die("ibv_post_send failed");
            
            active_sends++;

            // Opportunistic polling
            for (auto &rail : send_rails) {
                struct ibv_wc wc;
                while (ibv_poll_cq(rail.cq, 1, &wc) > 0) {
                    if (wc.status != IBV_WC_SUCCESS) {
                        fprintf(stderr, "RDMA Write failed: %s\n", ibv_wc_status_str(wc.status));
                        die("RDMA Write failed");
                    }
                    active_sends--;
                }
            }

            offset += len;
            chunk_idx++;
        }

        // Wait for completion
        while (active_sends > 0) {
            for (auto &rail : send_rails) {
                struct ibv_wc wc;
                while (ibv_poll_cq(rail.cq, 1, &wc) > 0) {
                    if (wc.status != IBV_WC_SUCCESS) {
                        fprintf(stderr, "RDMA Write failed: %s\n", ibv_wc_status_str(wc.status));
                        die("RDMA Write failed");
                    }
                    active_sends--;
                }
            }
        }

        double t_end = get_time();
        printf("Forwarded %lu bytes to successor. Time: %.4fs\n", 
               ring_buffer.size(), t_end - t_send_start);

        // Signal completion
        char done = 1;
        write(send_sockfd, &done, 1);
        close(send_sockfd);
    }

    // ============ SAVE OUTPUT (if last node) ============
    if (is_last) {
        printf("Final node - decompressing and saving...\n");
        
        try {
            std::vector<char> original_data = decompress_data(
                ring_buffer.data(),
                meta.compressed_size,
                meta.original_size
            );

            std::string out_filename = "ring_output_" + std::string(meta.filename);
            FILE *fp = fopen(out_filename.c_str(), "wb");
            if (fp) {
                fwrite(original_data.data(), 1, original_data.size(), fp);
                fclose(fp);
                printf("SUCCESS: Saved ring output to '%s' (%lu bytes)\n", 
                       out_filename.c_str(), original_data.size());
            }
        } catch (const std::exception &e) {
            printf("Error: %s\n", e.what());
        }
    }

    printf("Ring Node %d: Complete.\n", node_id);
    return 0;
}
