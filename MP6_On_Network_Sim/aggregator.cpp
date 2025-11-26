#include "m6_common.h"
#include "compress.h"
#include <fstream>
#include <vector>
#include <string>

// Per-sender connection state
struct SenderConnection {
    std::string sender_id;
    int sockfd;
    std::vector<struct ibv_qp*> qps;  // One QP per rail
    std::vector<QPInfo> remote_infos;
    std::vector<char> buffer;         // Dedicated receive buffer
    FileMetadata meta;
    size_t buffer_offset;             // Offset in aggregated buffer
};

// Shared RDMA device context
struct DeviceContext {
    struct ibv_context *ctx;
    struct ibv_pd *pd;
    struct ibv_mr *mr;
    struct ibv_cq *cq;
    struct ibv_port_attr port_attr;
    QPInfo local_info_base;
};

std::vector<DeviceContext> devices;
std::vector<SenderConnection> senders;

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
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <num_senders>\n", argv[0]);
        return 1;
    }

    int num_senders = atoi(argv[1]);
    if (num_senders <= 0) {
        fprintf(stderr, "Error: num_senders must be positive\n");
        return 1;
    }

    srand48(getpid() * time(NULL));
    printf("Aggregator waiting for %d senders...\n", num_senders);

    // 1. Setup TCP Listener
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in serv_addr;
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_addr.s_addr = INADDR_ANY;
    serv_addr.sin_port = htons(TCP_PORT);

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    if (bind(listen_fd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0)
        die("Bind failed");

    listen(listen_fd, num_senders);

    // 2. Accept connections and receive metadata
    size_t total_buffer_size = 0;
    for (int i = 0; i < num_senders; ++i) {
        SenderConnection sender;
        
        sender.sockfd = accept(listen_fd, nullptr, nullptr);
        if (sender.sockfd < 0) die("Accept failed");

        // Receive sender ID and metadata
        char sender_id[64];
        read(sender.sockfd, sender_id, sizeof(sender_id));
        sender.sender_id = sender_id;
        
        read(sender.sockfd, &sender.meta, sizeof(FileMetadata));
        
        printf("Sender %d: %s, file=%s, compressed_size=%lu\n", 
               i, sender.sender_id.c_str(), sender.meta.filename, sender.meta.compressed_size);

        sender.buffer_offset = total_buffer_size;
        total_buffer_size += sender.meta.compressed_size;
        
        senders.push_back(sender);
    }

    printf("Total buffer size needed: %lu bytes\n", total_buffer_size);

    // 3. Allocate aggregated buffer
    std::vector<char> aggregated_buffer(total_buffer_size);

    // 4. Setup RDMA Devices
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

        dev.cq = ibv_create_cq(dev.ctx, CQ_DEPTH * num_senders, nullptr, nullptr, 0);
        if (!dev.cq) die("ibv_create_cq failed");

        dev.mr = ibv_reg_mr(dev.pd, aggregated_buffer.data(), aggregated_buffer.size(), 
                           IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
        if (!dev.mr) die("ibv_reg_mr failed");

        ibv_query_port(dev.ctx, IB_PORT, &dev.port_attr);
        dev.local_info_base.lid = dev.port_attr.lid;
        dev.local_info_base.psn = lrand48() & 0xffffff;
        dev.local_info_base.rkey = dev.mr->rkey;
        dev.local_info_base.addr = (uint64_t)aggregated_buffer.data();

        if (ibv_query_gid(dev.ctx, IB_PORT, 0, &dev.local_info_base.gid)) {
            fprintf(stderr, "Warning: ibv_query_gid failed\n");
            memset(&dev.local_info_base.gid, 0, sizeof(dev.local_info_base.gid));
        }

        devices.push_back(dev);
    }
    ibv_free_device_list(dev_list);

    // 5. Exchange QP Info with all senders
    for (auto &sender : senders) {
        int num_rails;
        read(sender.sockfd, &num_rails, sizeof(num_rails));

        for (int rail = 0; rail < num_rails; ++rail) {
            DeviceContext &dev = devices[rail % devices.size()];
            
            struct ibv_qp *qp = create_qp(dev);
            sender.qps.push_back(qp);

            QPInfo local_info = dev.local_info_base;
            local_info.qp_num = qp->qp_num;
            local_info.addr = (uint64_t)aggregated_buffer.data() + sender.buffer_offset;

            QPInfo remote_info;
            read(sender.sockfd, &remote_info, sizeof(QPInfo));
            sender.remote_infos.push_back(remote_info);
            
            write(sender.sockfd, &local_info, sizeof(QPInfo));

            connect_qp(qp, dev, remote_info);
        }
        printf("RDMA connection established with sender: %s\n", sender.sender_id.c_str());
    }

    printf("All RDMA connections established. Waiting for data...\n");

    // 6. Wait for all senders to complete (TCP barrier)
    double t_start = get_time();
    for (auto &sender : senders) {
        char done;
        read(sender.sockfd, &done, 1);
        printf("Sender %s completed transfer\n", sender.sender_id.c_str());
        close(sender.sockfd);
    }
    double t_end = get_time();

    printf("\nAll transfers complete. Time: %.4fs\n", t_end - t_start);
    printf("Aggregate throughput: %.2f MB/s\n", 
           (double)total_buffer_size / (1024*1024) / (t_end - t_start));

    // 7. Decompress and save each sender's data
    printf("\nProcessing received data...\n");
    for (size_t i = 0; i < senders.size(); ++i) {
        auto &sender = senders[i];
        
        printf("  Decompressing data from %s...\n", sender.sender_id.c_str());
        
        try {
            std::vector<char> original_data = decompress_data(
                aggregated_buffer.data() + sender.buffer_offset,
                sender.meta.compressed_size,
                sender.meta.original_size
            );

            std::string out_filename = "aggregated_" + sender.sender_id + "_" + sender.meta.filename;
            FILE *fp = fopen(out_filename.c_str(), "wb");
            if (fp) {
                fwrite(original_data.data(), 1, original_data.size(), fp);
                fclose(fp);
                printf("  Saved: %s (%lu bytes)\n", out_filename.c_str(), original_data.size());
            }
        } catch (const std::exception &e) {
            printf("  Error processing %s: %s\n", sender.sender_id.c_str(), e.what());
        }
    }

    close(listen_fd);
    printf("\nAggregation complete!\n");
    return 0;
}
