#include "m6_common.h"
#include "compress.h"
#include <fstream>
#include <vector>
#include <string>

// Shared resources across all connections (per device)
struct DeviceContext {
    struct ibv_context *ctx;
    struct ibv_pd *pd;
    struct ibv_mr *mr;
    struct ibv_cq *cq;
    struct ibv_port_attr port_attr;
    QPInfo local_info_base; // LID, GID, etc. (excluding QP num)
};

// Per-receiver connection state
struct Receiver {
    std::string ip;
    int sockfd;
    std::vector<struct ibv_qp*> qps; // One QP per device/rail
    std::vector<QPInfo> remote_infos;
};

std::vector<DeviceContext> devices;
std::vector<Receiver> receivers;

// Function to create QP for a specific device and receiver
struct ibv_qp* create_qp(DeviceContext &dev) {
    struct ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = dev.cq;
    qp_init_attr.recv_cq = dev.cq;
    qp_init_attr.cap.max_send_wr = CQ_DEPTH;
    qp_init_attr.cap.max_recv_wr = CQ_DEPTH;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;
    qp_init_attr.qp_type = IBV_QPT_RC;

    struct ibv_qp *qp = ibv_create_qp(dev.pd, &qp_init_attr);
    if (!qp) die("ibv_create_qp failed");
    return qp;
}

void connect_qp(struct ibv_qp *qp, DeviceContext &dev, QPInfo &remote_info) {
    struct ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_INIT;
    attr.pkey_index = 0;
    attr.port_num = IB_PORT;
    attr.qp_access_flags = IBV_ACCESS_REMOTE_WRITE | IBV_ACCESS_LOCAL_WRITE;

    if (ibv_modify_qp(qp, &attr,
        IBV_QP_STATE | IBV_QP_PKEY_INDEX | IBV_QP_PORT | IBV_QP_ACCESS_FLAGS))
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

    // RoCE support
    if (remote_info.lid == 0) {
        attr.ah_attr.is_global = 1;
        attr.ah_attr.grh.dgid = remote_info.gid;
        attr.ah_attr.grh.sgid_index = 0;
        attr.ah_attr.grh.hop_limit = 1;
    }

    if (ibv_modify_qp(qp, &attr,
        IBV_QP_STATE | IBV_QP_AV | IBV_QP_PATH_MTU | IBV_QP_DEST_QPN |
        IBV_QP_RQ_PSN | IBV_QP_MAX_DEST_RD_ATOMIC | IBV_QP_MIN_RNR_TIMER))
        die("Failed to modify QP to RTR");

    memset(&attr, 0, sizeof(attr));
    attr.qp_state = IBV_QPS_RTS;
    attr.timeout = 14;
    attr.retry_cnt = 7;
    attr.rnr_retry = 7;
    attr.sq_psn = dev.local_info_base.psn;
    attr.max_rd_atomic = 1;

    if (ibv_modify_qp(qp, &attr,
        IBV_QP_STATE | IBV_QP_TIMEOUT | IBV_QP_RETRY_CNT |
        IBV_QP_RNR_RETRY | IBV_QP_SQ_PSN | IBV_QP_MAX_QP_RD_ATOMIC))
        die("Failed to modify QP to RTS");
}

int main(int argc, char *argv[]) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <filename> <receiver_ip1> [receiver_ip2 ...]\n", argv[0]);
        return 1;
    }

    srand48(getpid() * time(NULL));

    // 1. Read File
    const char* filename = argv[1];
    std::vector<std::string> receiver_ips;
    for (int i = 2; i < argc; ++i) {
        receiver_ips.push_back(argv[i]);
    }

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

    // 2. Setup Local IB Devices (Shared Resources)
    int num_devices;
    struct ibv_device **dev_list = ibv_get_device_list(&num_devices);
    if (!dev_list) die("ibv_get_device_list failed");

    printf("Found %d IB devices\n", num_devices);
    int rails_to_use = std::min(MAX_RAILS, num_devices); 
    
    for (int i = 0; i < rails_to_use; ++i) {
        DeviceContext dev;
        dev.ctx = ibv_open_device(dev_list[i]);
        if (!dev.ctx) die("ibv_open_device failed");
        
        printf("Rail %d: Using IB Device: %s\n", i, ibv_get_device_name(dev_list[i]));

        dev.pd = ibv_alloc_pd(dev.ctx);
        if (!dev.pd) die("ibv_alloc_pd failed");

        dev.cq = ibv_create_cq(dev.ctx, CQ_DEPTH * receiver_ips.size(), nullptr, nullptr, 0); // Larger CQ for multiple receivers
        if (!dev.cq) die("ibv_create_cq failed");

        dev.mr = ibv_reg_mr(dev.pd, compressed_data.data(), compressed_data.size(), IBV_ACCESS_LOCAL_WRITE);
        if (!dev.mr) die("ibv_reg_mr failed");

        ibv_query_port(dev.ctx, IB_PORT, &dev.port_attr);
        dev.local_info_base.lid = dev.port_attr.lid;
        dev.local_info_base.psn = lrand48() & 0xffffff;
        dev.local_info_base.rkey = dev.mr->rkey;
        dev.local_info_base.addr = (uint64_t)compressed_data.data();

        if (ibv_query_gid(dev.ctx, IB_PORT, 0, &dev.local_info_base.gid)) {
            fprintf(stderr, "Warning: ibv_query_gid failed\n");
            memset(&dev.local_info_base.gid, 0, sizeof(dev.local_info_base.gid));
        }

        devices.push_back(dev);
    }
    ibv_free_device_list(dev_list);

    // 3. Connect to All Receivers
    for (const auto& ip : receiver_ips) {
        Receiver rx;
        rx.ip = ip;
        
        // TCP Connect
        rx.sockfd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in serv_addr;
        serv_addr.sin_family = AF_INET;
        serv_addr.sin_port = htons(TCP_PORT);
        inet_pton(AF_INET, ip.c_str(), &serv_addr.sin_addr);

        if (connect(rx.sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
            fprintf(stderr, "Failed to connect to %s\n", ip.c_str());
            continue; // Skip this receiver if failed
        }
        printf("Connected to %s\n", ip.c_str());

        // Send Metadata
        FileMetadata meta;
        meta.original_size = file_size;
        meta.compressed_size = compressed_data.size();
        meta.num_chunks = (compressed_data.size() + MAX_CHUNK_SIZE - 1) / MAX_CHUNK_SIZE;
        strncpy(meta.filename, filename, 255);
        meta.filename[255] = '\0';
        write(rx.sockfd, &meta, sizeof(meta));

        // Exchange QP Info
        int num_rails = devices.size();
        write(rx.sockfd, &num_rails, sizeof(num_rails));

        for (auto &dev : devices) {
            struct ibv_qp *qp = create_qp(dev);
            rx.qps.push_back(qp);

            QPInfo local_info = dev.local_info_base;
            local_info.qp_num = qp->qp_num; // Unique QP per connection

            write(rx.sockfd, &local_info, sizeof(QPInfo));
            
            QPInfo remote_info;
            read(rx.sockfd, &remote_info, sizeof(QPInfo));
            rx.remote_infos.push_back(remote_info);

            connect_qp(qp, dev, remote_info);
        }
        receivers.push_back(rx);
    }

    if (receivers.empty()) die("No receivers connected");
    printf("Established RDMA connections to %lu receivers\n", receivers.size());

    // 4. Broadcast Data
    size_t offset = 0;
    int chunk_idx = 0;
    int active_sends = 0; // Global active sends count (simplified flow control)

    double t_send_start = get_time();

    while (offset < compressed_data.size()) {
        // Flow control
        while (active_sends >= (CQ_DEPTH - 1) * receivers.size()) {
             for (auto &dev : devices) {
                struct ibv_wc wc;
                while (ibv_poll_cq(dev.cq, 1, &wc) > 0) {
                    if (wc.status != IBV_WC_SUCCESS) {
                        fprintf(stderr, "Flow Control: RDMA Write failed with status %d (%s)\n", 
                                wc.status, ibv_wc_status_str(wc.status));
                        die("RDMA Write failed");
                    }
                    active_sends--;
                }
            }
        }

        size_t len = std::min((size_t)MAX_CHUNK_SIZE, compressed_data.size() - offset);
        int dev_idx = chunk_idx % devices.size();
        DeviceContext &dev = devices[dev_idx];

        struct ibv_sge sge;
        sge.addr = (uint64_t)compressed_data.data() + offset;
        sge.length = len;
        sge.lkey = dev.mr->lkey;

        // Post send to ALL receivers
        for (auto &rx : receivers) {
            struct ibv_send_wr wr, *bad_wr;
            memset(&wr, 0, sizeof(wr));
            wr.wr_id = chunk_idx;
            wr.opcode = IBV_WR_RDMA_WRITE;
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = rx.remote_infos[dev_idx].addr + offset;
            wr.wr.rdma.rkey = rx.remote_infos[dev_idx].rkey;

            if (ibv_post_send(rx.qps[dev_idx], &wr, &bad_wr))
                die("ibv_post_send failed");
            
            active_sends++;
        }

        // Opportunistic polling
        for (auto &dev : devices) {
            struct ibv_wc wc;
            while (ibv_poll_cq(dev.cq, 1, &wc) > 0) {
                if (wc.status != IBV_WC_SUCCESS) {
                    fprintf(stderr, "Opp Polling: RDMA Write failed with status %d (%s)\n", 
                            wc.status, ibv_wc_status_str(wc.status));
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
        for (auto &dev : devices) {
            struct ibv_wc wc;
            while (ibv_poll_cq(dev.cq, 1, &wc) > 0) {
                if (wc.status != IBV_WC_SUCCESS) {
                    fprintf(stderr, "Final Wait: RDMA Write failed with status %d (%s)\n", 
                            wc.status, ibv_wc_status_str(wc.status));
                    die("RDMA Write failed");
                }
                active_sends--;
            }
        }
    }

    // Send completion signal
    char done = 1;
    for (auto &rx : receivers) {
        write(rx.sockfd, &done, 1);
        close(rx.sockfd);
    }

    double t_end = get_time();
    double total_bytes = compressed_data.size() * receivers.size();
    printf("Broadcast Complete. Time: %.4fs, Aggregate Throughput: %.2f MB/s\n", 
           t_end - t_send_start, (double)total_bytes / (1024*1024) / (t_end - t_send_start));

    return 0;
}
