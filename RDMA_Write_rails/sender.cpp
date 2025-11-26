#include "m6_common.h"
#include "compress.h"
#include <fstream>
#include <vector>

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

// Function to create QP and transition to RTS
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

    // RoCE support (if LID is 0, likely RoCE)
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
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <server_ip> <filename>\n", argv[0]);
        return 1;
    }

    srand48(getpid() * time(NULL));

    // 1. Read File
    const char* filename = argv[2];
    std::ifstream file(filename, std::ios::binary | std::ios::ate);
    if (!file) die("Cannot open input file");
    
    size_t file_size = file.tellg();
    file.seekg(0, std::ios::beg);
    
    std::vector<char> file_data(file_size);
    if (!file.read(file_data.data(), file_size)) die("Cannot read input file");
    
    printf("Original Size: %lu bytes\n", file_size);

    // Compress
    double t_start = get_time();
    std::vector<char> compressed_data = compress_data(file_data.data(), file_size);
    double t_comp = get_time();
    printf("Compressed Size: %lu bytes (Ratio: %.2f), Time: %.4fs\n", 
           compressed_data.size(), (double)file_size/compressed_data.size(), t_comp - t_start);

    // 2. Setup RDMA Rails
    int num_devices;
    struct ibv_device **dev_list = ibv_get_device_list(&num_devices);
    if (!dev_list) die("ibv_get_device_list failed");

    printf("Found %d IB devices\n", num_devices);
    
    int rails_to_use = std::min(MAX_RAILS, num_devices); 
    
    for (int i = 0; i < rails_to_use; ++i) {
        IBContext rail;
        rail.ctx = ibv_open_device(dev_list[i]);
        if (!rail.ctx) die("ibv_open_device failed");
        setup_rail(rail, IB_PORT);
        rails.push_back(rail);
    }
    ibv_free_device_list(dev_list);

    // Register memory
    for (auto &rail : rails) {
        rail.mr = ibv_reg_mr(rail.pd, compressed_data.data(), compressed_data.size(), IBV_ACCESS_LOCAL_WRITE);
        if (!rail.mr) die("ibv_reg_mr failed");
        rail.local_info.rkey = rail.mr->rkey;
        rail.local_info.addr = (uint64_t)compressed_data.data();
    }

    // 3. TCP Connection Exchange
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in serv_addr;
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons(TCP_PORT);
    inet_pton(AF_INET, argv[1], &serv_addr.sin_addr);

    if (connect(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0)
        die("TCP connect failed");

    // Send Metadata
    FileMetadata meta;
    meta.original_size = file_size;
    meta.compressed_size = compressed_data.size();
    meta.num_chunks = (compressed_data.size() + MAX_CHUNK_SIZE - 1) / MAX_CHUNK_SIZE;
    strncpy(meta.filename, filename, 255);
    meta.filename[255] = '\0';
    
    write(sockfd, &meta, sizeof(meta));

    // Exchange QP Info
    int num_rails = rails.size();
    write(sockfd, &num_rails, sizeof(num_rails));

    for (auto &rail : rails) {
        write(sockfd, &rail.local_info, sizeof(QPInfo));
        read(sockfd, &rail.remote_info, sizeof(QPInfo));
        connect_qp(rail);
    }

    printf("RDMA Connection Established on %d rails\n", num_rails);

    // 4. Send Data (Striping)
    size_t offset = 0;
    int chunk_idx = 0;
    int active_sends = 0;

    double t_send_start = get_time();

    while (offset < compressed_data.size()) {
        // Flow control: Wait if too many active sends
        while (active_sends >= CQ_DEPTH - 1) {
             for (auto &rail : rails) {
                struct ibv_wc wc;
                while (ibv_poll_cq(rail.cq, 1, &wc) > 0) {
                    if (wc.status != IBV_WC_SUCCESS) die("RDMA Write failed");
                    active_sends--;
                }
            }
        }

        size_t len = std::min((size_t)MAX_CHUNK_SIZE, compressed_data.size() - offset);
        int rail_idx = chunk_idx % num_rails;
        IBContext &rail = rails[rail_idx];

        struct ibv_sge sge;
        sge.addr = (uint64_t)compressed_data.data() + offset;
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
        struct ibv_wc wc;
        if (ibv_poll_cq(rail.cq, 1, &wc) > 0) {
            if (wc.status != IBV_WC_SUCCESS) die("RDMA Write failed");
            active_sends--;
        }

        offset += len;
        chunk_idx++;
    }

    // Wait for remaining completions
    while (active_sends > 0) {
        for (auto &rail : rails) {
            struct ibv_wc wc;
            if (ibv_poll_cq(rail.cq, 1, &wc) > 0) {
                if (wc.status != IBV_WC_SUCCESS) die("RDMA Write failed");
                active_sends--;
            }
        }
    }

    // Send completion signal
    char done = 1;
    write(sockfd, &done, 1);

    double t_end = get_time();
    printf("Transfer Complete. Time: %.4fs, Throughput: %.2f MB/s\n", 
           t_end - t_send_start, (double)compressed_data.size() / (1024*1024) / (t_end - t_send_start));

    close(sockfd);
    return 0;
}
