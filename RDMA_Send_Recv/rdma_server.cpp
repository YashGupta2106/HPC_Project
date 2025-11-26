#include <infiniband/verbs.h>
#include <iostream>
#include <cstring>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <netinet/in.h>
#include <fstream>
#include <chrono>
#include <vector>
#include <cstdint>

#define CHUNK_SIZE (1024 * 1024)        // 1MB chunks
#define NUM_PREPOST_RECV 32              // Pre-post receive buffers for server
#define TCP_PORT 12345

// ==================== MESSAGE STRUCTURES ====================

// Control message: Server sends this to indicate readiness
struct ReadyMessage {
    uint32_t magic;  // 0xDEADBEEF
    uint32_t status; // 0 = ready
} __attribute__((packed));

// File header: Client sends this first
struct FileHeader {
    uint64_t filesize;
    uint32_t filename_len;
    char filename[256];
} __attribute__((packed));

// Done message: Client sends this to indicate completion
struct DoneMessage {
    uint32_t magic;  // 0xCAFEBABE
    uint64_t total_bytes;
} __attribute__((packed));

// ==================== RDMA CONTEXT ====================

struct RDMAContext {
    ibv_context *ctx;
    ibv_pd *pd;
    
    // Send buffer (for READY message)
    ibv_mr *send_ready_mr;
    char *send_ready_buffer;
    
    // Receive buffers (for file header, chunks, DONE message)
    std::vector<ibv_mr*> recv_mr_list;
    std::vector<char*> recv_buffers;
    
    ibv_cq *cq;
    ibv_qp *qp;
};

// ==================== RDMA INITIALIZATION ====================

/**
 * Initialize RDMA context, allocate PD, register memory
 */
RDMAContext* init_rdma() {
    RDMAContext *rctx = new RDMAContext();
    
    // Get RDMA devices
    int num_devices;
    ibv_device **dev_list = ibv_get_device_list(&num_devices);
    if (!dev_list || num_devices == 0) {
        std::cerr << "❌ Failed to get RDMA devices\n";
        return nullptr;
    }

    // Open device
    rctx->ctx = ibv_open_device(dev_list[0]);
    if (!rctx->ctx) {
        std::cerr << "❌ Failed to open RDMA device\n";
        ibv_free_device_list(dev_list);
        return nullptr;
    }
    std::cout << "✓ Using RDMA device: " << ibv_get_device_name(dev_list[0]) << "\n";

    // Allocate protection domain
    rctx->pd = ibv_alloc_pd(rctx->ctx);
    if (!rctx->pd) {
        std::cerr << "❌ Failed to allocate protection domain\n";
        ibv_close_device(rctx->ctx);
        ibv_free_device_list(dev_list);
        return nullptr;
    }

    // ========== SEND BUFFER FOR READY MESSAGE ==========
    rctx->send_ready_buffer = new char[sizeof(ReadyMessage)];
    memset(rctx->send_ready_buffer, 0, sizeof(ReadyMessage));
    
    rctx->send_ready_mr = ibv_reg_mr(rctx->pd, rctx->send_ready_buffer, 
                                      sizeof(ReadyMessage),
                                      IBV_ACCESS_LOCAL_WRITE);
    if (!rctx->send_ready_mr) {
        std::cerr << "❌ Failed to register send READY buffer\n";
        ibv_dealloc_pd(rctx->pd);
        ibv_close_device(rctx->ctx);
        ibv_free_device_list(dev_list);
        return nullptr;
    }
    std::cout << "✓ Registered send READY buffer (" << sizeof(ReadyMessage) << " bytes)\n";

    // ========== RECEIVE BUFFERS FOR FILE DATA ==========
    std::cout << "✓ Pre-allocating " << NUM_PREPOST_RECV << " receive buffers (" 
              << CHUNK_SIZE << " bytes each)...\n";
    
    for (int i = 0; i < NUM_PREPOST_RECV; i++) {
        char *buf = new char[CHUNK_SIZE];
        memset(buf, 0, CHUNK_SIZE);
        
        ibv_mr *mr = ibv_reg_mr(rctx->pd, buf, CHUNK_SIZE,
                                IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
        if (!mr) {
            std::cerr << "❌ Failed to register MR for buffer " << i << "\n";
            ibv_dereg_mr(rctx->send_ready_mr);
            ibv_dealloc_pd(rctx->pd);
            ibv_close_device(rctx->ctx);
            ibv_free_device_list(dev_list);
            return nullptr;
        }
        
        rctx->recv_buffers.push_back(buf);
        rctx->recv_mr_list.push_back(mr);
    }

    // Create completion queue (for both SEND and RECV completions)
    rctx->cq = ibv_create_cq(rctx->ctx, 128, nullptr, nullptr, 0);
    if (!rctx->cq) {
        std::cerr << "❌ Failed to create completion queue\n";
        for (auto mr : rctx->recv_mr_list) {
            ibv_dereg_mr(mr);
        }
        ibv_dereg_mr(rctx->send_ready_mr);
        ibv_dealloc_pd(rctx->pd);
        ibv_close_device(rctx->ctx);
        ibv_free_device_list(dev_list);
        return nullptr;
    }
    std::cout << "✓ Created completion queue (capacity: 128)\n";

    // Create queue pair
    ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = rctx->cq;
    qp_init_attr.recv_cq = rctx->cq;
    qp_init_attr.qp_type = IBV_QPT_RC;
    qp_init_attr.cap.max_send_wr = 64;
    qp_init_attr.cap.max_recv_wr = 128;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;

    rctx->qp = ibv_create_qp(rctx->pd, &qp_init_attr);
    if (!rctx->qp) {
        std::cerr << "❌ Failed to create queue pair\n";
        ibv_destroy_cq(rctx->cq);
        for (auto mr : rctx->recv_mr_list) {
            ibv_dereg_mr(mr);
        }
        ibv_dereg_mr(rctx->send_ready_mr);
        ibv_dealloc_pd(rctx->pd);
        ibv_close_device(rctx->ctx);
        ibv_free_device_list(dev_list);
        return nullptr;
    }
    std::cout << "✓ Created queue pair with number: " << rctx->qp->qp_num << "\n";

    // Transition QP to INIT state
    ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_INIT;
    attr.pkey_index = 0;
    attr.port_num = 1;
    attr.qp_access_flags = IBV_ACCESS_REMOTE_WRITE | IBV_ACCESS_REMOTE_READ;

    if (ibv_modify_qp(rctx->qp, &attr,
                      IBV_QP_STATE | IBV_QP_PKEY_INDEX | IBV_QP_PORT | IBV_QP_ACCESS_FLAGS)) {
        std::cerr << "❌ Failed to transition QP to INIT\n";
        ibv_destroy_qp(rctx->qp);
        ibv_destroy_cq(rctx->cq);
        for (auto mr : rctx->recv_mr_list) {
            ibv_dereg_mr(mr);
        }
        ibv_dereg_mr(rctx->send_ready_mr);
        ibv_dealloc_pd(rctx->pd);
        ibv_close_device(rctx->ctx);
        ibv_free_device_list(dev_list);
        return nullptr;
    }

    ibv_free_device_list(dev_list);
    return rctx;
}

// ==================== UTILITY FUNCTIONS ====================

/**
 * Get port info from RDMA device
 */
int get_port_info(ibv_context *ctx, uint8_t port_num, ibv_port_attr *port_attr) {
    if (ibv_query_port(ctx, port_num, port_attr)) {
        std::cerr << "❌ Failed to query port info\n";
        return -1;
    }
    return 0;
}

/**
 * Get local GID from RDMA device
 */
int get_gid(ibv_context *ctx, uint8_t *gid) {
    ibv_gid gid_union;
    if (ibv_query_gid(ctx, 1, 0, &gid_union)) {
        std::cerr << "❌ Failed to query GID\n";
        return -1;
    }
    memcpy(gid, &gid_union, 16);
    return 0;
}

// ==================== CONNECTION MANAGEMENT ====================

struct CMConData {
    uint32_t qp_num;
    uint16_t lid;
    uint8_t gid[16];
} __attribute__((packed));

/**
 * Exchange RDMA connection information via TCP socket
 * Server listens, receives client info, sends server info
 */
int exchange_connection_data(RDMAContext *rctx, CMConData *remote_con_data) {
    int sockfd, newsockfd;
    struct sockaddr_in serv_addr, cli_addr;
    socklen_t clilen;

    // Create TCP socket
    sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        std::cerr << "❌ Failed to create socket\n";
        return -1;
    }

    // Set SO_REUSEADDR to allow restarting server
    int opt = 1;
    setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    // Bind socket to port
    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_addr.s_addr = INADDR_ANY;
    serv_addr.sin_port = htons(TCP_PORT);

    if (bind(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        std::cerr << "❌ Failed to bind socket\n";
        close(sockfd);
        return -1;
    }

    // Listen for incoming connection
    listen(sockfd, 1);
    std::cout << "✓ Listening for client on port " << TCP_PORT << "...\n";

    // Accept client connection
    clilen = sizeof(cli_addr);
    newsockfd = accept(sockfd, (struct sockaddr *)&cli_addr, &clilen);
    if (newsockfd < 0) {
        std::cerr << "❌ Failed to accept client connection\n";
        close(sockfd);
        return -1;
    }

    std::cout << "✓ Client connected!\n";

    // Prepare local connection data
    CMConData local_con_data;
    memset(&local_con_data, 0, sizeof(local_con_data));
    
    ibv_port_attr port_attr;
    if (get_port_info(rctx->ctx, 1, &port_attr)) {
        close(newsockfd);
        close(sockfd);
        return -1;
    }

    local_con_data.qp_num = rctx->qp->qp_num;
    local_con_data.lid = port_attr.lid;
    if (get_gid(rctx->ctx, local_con_data.gid)) {
        close(newsockfd);
        close(sockfd);
        return -1;
    }

    // Send server's connection info to client
    if (write(newsockfd, &local_con_data, sizeof(CMConData)) < 0) {
        std::cerr << "❌ Failed to send server connection data\n";
        close(newsockfd);
        close(sockfd);
        return -1;
    }

    // Receive client's connection info
    if (read(newsockfd, remote_con_data, sizeof(CMConData)) < 0) {
        std::cerr << "❌ Failed to receive client connection data\n";
        close(newsockfd);
        close(sockfd);
        return -1;
    }

    close(newsockfd);
    close(sockfd);
    return 0;
}

/**
 * Transition QP to RTR (Ready To Receive) state
 */
int modify_qp_to_rtr(ibv_qp *qp, uint32_t remote_qpn, uint16_t remote_lid, uint8_t *remote_gid) {
    ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_RTR;
    attr.path_mtu = IBV_MTU_1024;
    attr.dest_qp_num = remote_qpn;
    attr.rq_psn = 0;
    attr.max_dest_rd_atomic = 1;
    attr.min_rnr_timer = 12;
    attr.ah_attr.is_global = 1;
    attr.ah_attr.grh.dgid.global.subnet_prefix = ((uint64_t *)remote_gid)[0];
    attr.ah_attr.grh.dgid.global.interface_id = ((uint64_t *)remote_gid)[1];
    attr.ah_attr.grh.flow_label = 0;
    attr.ah_attr.grh.sgid_index = 0;
    attr.ah_attr.grh.hop_limit = 255;
    attr.ah_attr.dlid = remote_lid;
    attr.ah_attr.sl = 0;
    attr.ah_attr.src_path_bits = 0;
    attr.ah_attr.port_num = 1;

    if (ibv_modify_qp(qp, &attr,
                      IBV_QP_STATE | IBV_QP_AV | IBV_QP_PATH_MTU | IBV_QP_DEST_QPN | 
                      IBV_QP_RQ_PSN | IBV_QP_MAX_DEST_RD_ATOMIC | IBV_QP_MIN_RNR_TIMER)) {
        std::cerr << "❌ Failed to transition QP to RTR\n";
        return -1;
    }
    return 0;
}

/**
 * Transition QP to RTS (Ready To Send) state
 */
int modify_qp_to_rts(ibv_qp *qp) {
    ibv_qp_attr attr = {};
    attr.qp_state = IBV_QPS_RTS;
    attr.sq_psn = 0;
    attr.timeout = 14;
    attr.retry_cnt = 7;
    attr.rnr_retry = 7;
    attr.max_rd_atomic = 1;

    if (ibv_modify_qp(qp, &attr,
                      IBV_QP_STATE | IBV_QP_TIMEOUT | IBV_QP_RETRY_CNT | IBV_QP_RNR_RETRY | 
                      IBV_QP_SQ_PSN | IBV_QP_MAX_QP_RD_ATOMIC)) {
        std::cerr << "❌ Failed to transition QP to RTS\n";
        return -1;
    }
    return 0;
}

// ==================== SEND/RECV OPERATIONS ====================

/**
 * Pre-post all RECV work requests
 * These buffers will catch incoming file data from client
 */
int prepost_all_recv(RDMAContext *rctx) {
    std::cout << "✓ Pre-posting " << NUM_PREPOST_RECV << " RECV buffers...\n";
    
    for (int i = 0; i < NUM_PREPOST_RECV; i++) {
        ibv_sge sge = {};
        sge.addr = (uintptr_t)rctx->recv_buffers[i];
        sge.length = CHUNK_SIZE;
        sge.lkey = rctx->recv_mr_list[i]->lkey;

        ibv_recv_wr wr = {};
        wr.wr_id = i;  // Use buffer index as WR ID
        wr.sg_list = &sge;
        wr.num_sge = 1;

        ibv_recv_wr *bad_wr;
        if (ibv_post_recv(rctx->qp, &wr, &bad_wr)) {
            std::cerr << "❌ Failed to post RECV " << i << "\n";
            return -1;
        }
    }
    
    std::cout << "✓ All " << NUM_PREPOST_RECV << " RECV buffers pre-posted\n";
    return 0;
}

/**
 * Post a SEND work request for the READY message
 */
int post_send_ready(RDMAContext *rctx) {
    // Prepare READY message
    ReadyMessage *msg = (ReadyMessage *)rctx->send_ready_buffer;
    msg->magic = 0xDEADBEEF;
    msg->status = 0;

    ibv_sge sge = {};
    sge.addr = (uintptr_t)rctx->send_ready_buffer;
    sge.length = sizeof(ReadyMessage);
    sge.lkey = rctx->send_ready_mr->lkey;

    ibv_send_wr wr = {};
    wr.wr_id = 0xFFFF;  // Special ID for READY message
    wr.opcode = IBV_WR_SEND;
    wr.sg_list = &sge;
    wr.num_sge = 1;
    wr.send_flags = IBV_SEND_SIGNALED;  // Request completion notification

    ibv_send_wr *bad_wr;
    if (ibv_post_send(rctx->qp, &wr, &bad_wr)) {
        std::cerr << "❌ Failed to post SEND for READY\n";
        return -1;
    }
    return 0;
}

/**
 * Poll CQ for a SEND completion (READY message sent)
 * Returns: 0 = timeout, -1 = error, 1 = success
 */
int poll_for_send_completion(RDMAContext *rctx, int timeout_ms) {
    ibv_wc wc;
    auto start = std::chrono::high_resolution_clock::now();

    while (true) {
        int poll_result = ibv_poll_cq(rctx->cq, 1, &wc);

        if (poll_result < 0) {
            std::cerr << "❌ Poll CQ failed\n";
            return -1;
        }

        if (poll_result > 0) {
            // Got a completion
            if (wc.status != IBV_WC_SUCCESS) {
                std::cerr << "❌ SEND completion failed with status: " << wc.status << "\n";
                return -1;
            }

            if (wc.opcode == IBV_WC_SEND) {
                std::cout << "✓ READY message sent successfully\n";
                return 1;
            }
        }

        // Check timeout
        auto now = std::chrono::high_resolution_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - start);
        if (elapsed.count() > timeout_ms) {
            std::cerr << "❌ Timeout waiting for SEND completion\n";
            return 0;
        }

        usleep(100);
    }
}

/**
 * Poll CQ for RECV completions
 * Processes file header, chunks, and DONE message
 * Returns:
 *   0 = timeout
 *  -1 = error
 *   1 = got file header
 *   2 = got file data chunk
 *   3 = got DONE message
 */
int poll_for_recv_completion(RDMAContext *rctx, int timeout_ms, ibv_wc *wc_out) {
    ibv_wc wc;
    auto start = std::chrono::high_resolution_clock::now();

    while (true) {
        int poll_result = ibv_poll_cq(rctx->cq, 1, &wc);

        if (poll_result < 0) {
            std::cerr << "❌ Poll CQ failed\n";
            return -1;
        }

        if (poll_result > 0) {
            // Got a completion
            if (wc.status != IBV_WC_SUCCESS) {
                std::cerr << "❌ RECV completion failed with status: " << wc.status << "\n";
                std::cerr << "   (Status 2 = RNR_RETRY_EXC, likely client sent before server posted RECV)\n";
                return -1;
            }

            if (wc.opcode == IBV_WC_RECV) {
                // Copy completion info for caller
                *wc_out = wc;

                // Determine message type based on size
                if (wc.byte_len == sizeof(FileHeader)) {
                    return 1;  // File header
                } else if (wc.byte_len == sizeof(DoneMessage)) {
                    return 3;  // DONE message
                } else {
                    return 2;  // File data chunk
                }
            }
        }

        // Check timeout
        auto now = std::chrono::high_resolution_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - start);
        if (elapsed.count() > timeout_ms) {
            std::cerr << "❌ Timeout waiting for RECV completion\n";
            return 0;
        }

        usleep(100);
    }
}

/**
 * Repost a RECV buffer after it has been used
 */
int repost_recv(RDMAContext *rctx, int buffer_id) {
    ibv_sge sge = {};
    sge.addr = (uintptr_t)rctx->recv_buffers[buffer_id];
    sge.length = CHUNK_SIZE;
    sge.lkey = rctx->recv_mr_list[buffer_id]->lkey;

    ibv_recv_wr wr = {};
    wr.wr_id = buffer_id;
    wr.sg_list = &sge;
    wr.num_sge = 1;

    ibv_recv_wr *bad_wr;
    if (ibv_post_recv(rctx->qp, &wr, &bad_wr)) {
        std::cerr << "❌ Failed to repost RECV " << buffer_id << "\n";
        return -1;
    }
    return 0;
}

// ==================== FILE TRANSFER ====================

/**
 * Receive file from client
 * 1. Wait for file header
 * 2. Create output file
 * 3. Loop: receive data chunks, write to file
 * 4. Stop when DONE message received
 */
int recv_file(RDMAContext *rctx) {
    std::cout << "\n📥 Waiting for file header from client...\n";

    ibv_wc wc;
    
    // ========== RECEIVE HEADER ==========
    int header_result = poll_for_recv_completion(rctx, 10000, &wc);
    if (header_result <= 0 || header_result != 1) {
        std::cerr << "❌ Failed to receive file header\n";
        return -1;
    }

    FileHeader *header = (FileHeader *)rctx->recv_buffers[wc.wr_id];
    std::string filename = std::string(header->filename, header->filename_len);
    uint64_t filesize = header->filesize;

    std::cout << "✓ File header received:\n";
    std::cout << "   Filename: " << filename << "\n";
    std::cout << "   File size: " << filesize << " bytes\n";

    // Create output file
    std::string output_filename = "received_" + filename;
    std::ofstream outfile(output_filename, std::ios::binary);
    if (!outfile) {
        std::cerr << "❌ Failed to create output file: " << output_filename << "\n";
        return -1;
    }

    // Repost this RECV buffer
    if (repost_recv(rctx, wc.wr_id) < 0) {
        return -1;
    }

    // ========== RECEIVE FILE DATA ==========
    std::cout << "\n📥 Receiving file data...\n";
    
    uint64_t bytes_received = 0;
    auto start_time = std::chrono::high_resolution_clock::now();

    while (bytes_received < filesize) {
        int recv_result = poll_for_recv_completion(rctx, 10000, &wc);
        
        if (recv_result <= 0) {
            std::cerr << "❌ Failed to receive file data\n";
            outfile.close();
            return -1;
        }

        // Check if this is the DONE message
        if (recv_result == 3) {
            std::cout << "\n✓ DONE message received\n";
            
            // Verify total bytes
            DoneMessage *done_msg = (DoneMessage *)rctx->recv_buffers[wc.wr_id];
            if (done_msg->total_bytes != bytes_received) {
                std::cerr << "⚠️  Warning: Expected " << done_msg->total_bytes 
                          << " bytes but received " << bytes_received << "\n";
            }
            
            break;
        }

        // This should be file data (result == 2)
        if (recv_result == 2) {
            uint64_t bytes_to_write = std::min((uint64_t)wc.byte_len, filesize - bytes_received);
            outfile.write(rctx->recv_buffers[wc.wr_id], bytes_to_write);
            bytes_received += bytes_to_write;

            std::cout << "  [RECV] " << bytes_received << "/" << filesize << " bytes ("
                      << (100.0 * bytes_received / filesize) << "%)\n";

            // Repost this RECV buffer
            if (repost_recv(rctx, wc.wr_id) < 0) {
                outfile.close();
                return -1;
            }
        }
    }

    outfile.close();

    auto end_time = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time);
    
    if (duration.count() > 0) {
        double throughput = (double)filesize / (1024 * 1024) / (duration.count() / 1000.0);
        std::cout << "\n✅ File transfer complete!\n";
        std::cout << "   Output file: " << output_filename << "\n";
        std::cout << "   Total time: " << duration.count() << " ms\n";
        std::cout << "   Throughput: " << throughput << " MB/s\n";
    }

    return 0;
}

// ==================== CLEANUP ====================

/**
 * Cleanup and deallocate all RDMA resources
 */
void cleanup_rdma(RDMAContext *rctx) {
    if (!rctx) return;
    
    if (rctx->qp) {
        ibv_destroy_qp(rctx->qp);
    }
    
    if (rctx->cq) {
        ibv_destroy_cq(rctx->cq);
    }
    
    for (auto mr : rctx->recv_mr_list) {
        if (mr) {
            ibv_dereg_mr(mr);
        }
    }
    
    if (rctx->send_ready_mr) {
        ibv_dereg_mr(rctx->send_ready_mr);
    }
    
    for (auto buf : rctx->recv_buffers) {
        delete[] buf;
    }
    
    if (rctx->send_ready_buffer) {
        delete[] rctx->send_ready_buffer;
    }
    
    if (rctx->pd) {
        ibv_dealloc_pd(rctx->pd);
    }
    
    if (rctx->ctx) {
        ibv_close_device(rctx->ctx);
    }
    
    delete rctx;
}

// ==================== MAIN ====================

int main() {
    std::cout << "\n" << std::string(60, '=') << "\n";
    std::cout << "     RDMA FILE TRANSFER SERVER (SEND/RECV)\n";
    std::cout << std::string(60, '=') << "\n\n";

    // Initialize RDMA
    RDMAContext *rctx = init_rdma();
    if (!rctx) {
        std::cerr << "❌ RDMA initialization failed\n";
        return 1;
    }

    // Exchange connection info with client
    CMConData remote_con_data;
    memset(&remote_con_data, 0, sizeof(remote_con_data));
    
    if (exchange_connection_data(rctx, &remote_con_data) < 0) {
        std::cerr << "❌ Failed to exchange connection data\n";
        cleanup_rdma(rctx);
        return 1;
    }

    std::cout << "\n✓ Remote QP Number: " << remote_con_data.qp_num << "\n";
    std::cout << "✓ Remote LID: " << remote_con_data.lid << "\n";

    // Transition QP to RTR
    std::cout << "\n✓ Transitioning QP to RTR...\n";
    if (modify_qp_to_rtr(rctx->qp, remote_con_data.qp_num, remote_con_data.lid, 
                         remote_con_data.gid) < 0) {
        cleanup_rdma(rctx);
        return 1;
    }

    // Transition QP to RTS
    std::cout << "✓ Transitioning QP to RTS...\n";
    if (modify_qp_to_rts(rctx->qp) < 0) {
        cleanup_rdma(rctx);
        return 1;
    }

    std::cout << "✓ QP is now in RTS state\n";

    // ========== PRE-POST ALL RECV BUFFERS BEFORE SENDING READY ==========
    if (prepost_all_recv(rctx) < 0) {
        cleanup_rdma(rctx);
        return 1;
    }

    // ========== SEND READY MESSAGE TO CLIENT ==========
    std::cout << "\n✓ Sending READY message to client...\n";
    std::cout << "   (All RECV buffers are pre-posted and ready)\n";
    
    if (post_send_ready(rctx) < 0) {
        cleanup_rdma(rctx);
        return 1;
    }

    // Wait for READY to be sent
    if (poll_for_send_completion(rctx, 5000) <= 0) {
        std::cerr << "❌ Failed to send READY message\n";
        cleanup_rdma(rctx);
        return 1;
    }

    std::cout << "✅ READY message sent! Client can now start sending file...\n";

    // ========== RECEIVE FILE FROM CLIENT ==========
    if (recv_file(rctx) < 0) {
        cleanup_rdma(rctx);
        return 1;
    }

    // Cleanup
    cleanup_rdma(rctx);
    std::cout << "\n✓ Cleanup complete. Exiting.\n";
    return 0;
}