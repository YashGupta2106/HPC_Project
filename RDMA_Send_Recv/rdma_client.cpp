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
#define NUM_PREPOST_RECV 16              // Pre-post receive buffers for client
#define TCP_PORT 12345
#define SERVER_IP "127.0.0.1"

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
    
    // Receive buffers (for READY message and any control messages)
    ibv_mr *recv_control_mr;
    char *recv_control_buffer;
    
    // Send buffers (for file header, chunks, DONE message)
    ibv_mr *send_mr;
    char *send_buffer;
    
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

    // ========== RECEIVE BUFFER FOR CONTROL MESSAGES ==========
    // This is for receiving the READY message from server
    rctx->recv_control_buffer = new char[sizeof(ReadyMessage)];
    memset(rctx->recv_control_buffer, 0, sizeof(ReadyMessage));
    
    rctx->recv_control_mr = ibv_reg_mr(rctx->pd, rctx->recv_control_buffer, 
                                        sizeof(ReadyMessage),
                                        IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE);
    if (!rctx->recv_control_mr) {
        std::cerr << "❌ Failed to register receive control buffer\n";
        ibv_dealloc_pd(rctx->pd);
        ibv_close_device(rctx->ctx);
        ibv_free_device_list(dev_list);
        return nullptr;
    }
    std::cout << "✓ Registered receive control buffer (" << sizeof(ReadyMessage) << " bytes)\n";

    // ========== SEND BUFFER FOR FILE DATA ==========
    // This is for sending file header and chunks
    rctx->send_buffer = new char[CHUNK_SIZE];
    memset(rctx->send_buffer, 0, CHUNK_SIZE);
    
    rctx->send_mr = ibv_reg_mr(rctx->pd, rctx->send_buffer, CHUNK_SIZE,
                               IBV_ACCESS_LOCAL_WRITE);
    if (!rctx->send_mr) {
        std::cerr << "❌ Failed to register send buffer\n";
        ibv_dereg_mr(rctx->recv_control_mr);
        ibv_dealloc_pd(rctx->pd);
        ibv_close_device(rctx->ctx);
        ibv_free_device_list(dev_list);
        return nullptr;
    }
    std::cout << "✓ Registered send buffer (" << CHUNK_SIZE << " bytes)\n";

    // Create completion queue (for both SEND and RECV completions)
    rctx->cq = ibv_create_cq(rctx->ctx, 64, nullptr, nullptr, 0);
    if (!rctx->cq) {
        std::cerr << "❌ Failed to create completion queue\n";
        ibv_dereg_mr(rctx->send_mr);
        ibv_dereg_mr(rctx->recv_control_mr);
        ibv_dealloc_pd(rctx->pd);
        ibv_close_device(rctx->ctx);
        ibv_free_device_list(dev_list);
        return nullptr;
    }
    std::cout << "✓ Created completion queue\n";

    // Create queue pair
    ibv_qp_init_attr qp_init_attr = {};
    qp_init_attr.send_cq = rctx->cq;
    qp_init_attr.recv_cq = rctx->cq;
    qp_init_attr.qp_type = IBV_QPT_RC;
    qp_init_attr.cap.max_send_wr = 64;
    qp_init_attr.cap.max_recv_wr = 64;
    qp_init_attr.cap.max_send_sge = 1;
    qp_init_attr.cap.max_recv_sge = 1;

    rctx->qp = ibv_create_qp(rctx->pd, &qp_init_attr);
    if (!rctx->qp) {
        std::cerr << "❌ Failed to create queue pair\n";
        ibv_destroy_cq(rctx->cq);
        ibv_dereg_mr(rctx->send_mr);
        ibv_dereg_mr(rctx->recv_control_mr);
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
        ibv_dereg_mr(rctx->send_mr);
        ibv_dereg_mr(rctx->recv_control_mr);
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

/**
 * Get error string for work completion status
 */
const char* wc_status_to_string(enum ibv_wc_status status) {
    switch(status) {
        case IBV_WC_SUCCESS: return "SUCCESS";
        case IBV_WC_LOC_LEN_ERR: return "LOC_LEN_ERR";
        case IBV_WC_LOC_QP_OP_ERR: return "LOC_QP_OP_ERR";
        case IBV_WC_LOC_EEC_OP_ERR: return "LOC_EEC_OP_ERR";
        case IBV_WC_LOC_PROT_ERR: return "LOC_PROT_ERR";
        case IBV_WC_WR_FLUSH_ERR: return "WR_FLUSH_ERR";
        case IBV_WC_MW_BIND_ERR: return "MW_BIND_ERR";
        case IBV_WC_BAD_RESP_ERR: return "BAD_RESP_ERR";
        case IBV_WC_LOC_ACCESS_ERR: return "LOC_ACCESS_ERR";
        case IBV_WC_REM_INV_REQ_ERR: return "REM_INV_REQ_ERR";
        case IBV_WC_REM_ACCESS_ERR: return "REM_ACCESS_ERR";
        case IBV_WC_REM_OP_ERR: return "REM_OP_ERR";
        case IBV_WC_RETRY_EXC_ERR: return "RETRY_EXC_ERR";
        case IBV_WC_RNR_RETRY_EXC_ERR: return "RNR_RETRY_EXC_ERR";
        case IBV_WC_LOC_RDD_VIOL_ERR: return "LOC_RDD_VIOL_ERR";
        case IBV_WC_REM_INV_RD_REQ_ERR: return "REM_INV_RD_REQ_ERR";
        case IBV_WC_REM_ABORT_ERR: return "REM_ABORT_ERR";
        case IBV_WC_INV_EECN_ERR: return "INV_EECN_ERR";
        case IBV_WC_INV_EEC_STATE_ERR: return "INV_EEC_STATE_ERR";
        case IBV_WC_FATAL_ERR: return "FATAL_ERR";
        case IBV_WC_RESP_TIMEOUT_ERR: return "RESP_TIMEOUT_ERR";
        case IBV_WC_GENERAL_ERR: return "GENERAL_ERR";
        default: return "UNKNOWN";
    }
}

// ==================== CONNECTION MANAGEMENT ====================

struct CMConData {
    uint32_t qp_num;
    uint16_t lid;
    uint8_t gid[16];
} __attribute__((packed));

/**
 * Exchange RDMA connection information via TCP socket
 * Client connects to server, receives server info, sends client info
 */
int exchange_connection_data(RDMAContext *rctx, CMConData *remote_con_data) {
    int sockfd;
    struct sockaddr_in serv_addr;

    sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        std::cerr << "❌ Failed to create socket\n";
        return -1;
    }

    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons(TCP_PORT);

    if (inet_pton(AF_INET, SERVER_IP, &serv_addr.sin_addr) <= 0) {
        std::cerr << "❌ Invalid server IP address\n";
        close(sockfd);
        return -1;
    }

    std::cout << "✓ Connecting to server at " << SERVER_IP << ":" << TCP_PORT << "...\n";
    
    // Retry connection a few times
    int retry_count = 0;
    while (connect(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        retry_count++;
        if (retry_count > 10) {
            std::cerr << "❌ Connection failed after 10 retries\n";
            close(sockfd);
            return -1;
        }
        std::cout << "  Reconnecting... (attempt " << retry_count << ")\n";
        sleep(1);
        close(sockfd);
        sockfd = socket(AF_INET, SOCK_STREAM, 0);
    }

    std::cout << "✓ Connected to server!\n";

    // Prepare local connection data
    CMConData local_con_data;
    memset(&local_con_data, 0, sizeof(local_con_data));
    
    ibv_port_attr port_attr;
    if (get_port_info(rctx->ctx, 1, &port_attr)) {
        close(sockfd);
        return -1;
    }

    local_con_data.qp_num = rctx->qp->qp_num;
    local_con_data.lid = port_attr.lid;
    if (get_gid(rctx->ctx, local_con_data.gid)) {
        close(sockfd);
        return -1;
    }

    // Receive server's connection info first
    if (read(sockfd, remote_con_data, sizeof(CMConData)) < 0) {
        std::cerr << "❌ Failed to receive server connection data\n";
        close(sockfd);
        return -1;
    }

    // Send client's connection info
    if (write(sockfd, &local_con_data, sizeof(CMConData)) < 0) {
        std::cerr << "❌ Failed to send client connection data\n";
        close(sockfd);
        return -1;
    }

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
 * Pre-post a RECV work request for the control buffer
 * Used to receive the READY message from server
 * Returns 0 on success, -1 on failure
 */
int post_recv_control(RDMAContext *rctx) {
    ibv_sge sge = {};
    sge.addr = (uintptr_t)rctx->recv_control_buffer;
    sge.length = sizeof(ReadyMessage);
    sge.lkey = rctx->recv_control_mr->lkey;

    ibv_recv_wr wr = {};
    wr.wr_id = 0xFFFF;  // Special ID for control message
    wr.sg_list = &sge;
    wr.num_sge = 1;

    ibv_recv_wr *bad_wr;
    if (ibv_post_recv(rctx->qp, &wr, &bad_wr)) {
        std::cerr << "❌ Failed to post RECV for control message\n";
        return -1;
    }
    return 0;
}

/**
 * Poll CQ for a RECV completion (receiving READY message)
 * WITH RETRY LOGIC for RNR errors
 * 
 * Returns:
 *   1 = success (READY received)
 *   0 = timeout (didn't receive)
 *  -1 = fatal error
 */
int poll_for_recv_completion_with_retry(RDMAContext *rctx, int timeout_ms) {
    ibv_wc wc;
    auto start = std::chrono::high_resolution_clock::now();
    int rnr_retry_count = 0;
    int max_rnr_retries = 5;

    while (true) {
        int poll_result = ibv_poll_cq(rctx->cq, 1, &wc);

        if (poll_result < 0) {
            std::cerr << "❌ Poll CQ failed\n";
            return -1;
        }

        if (poll_result > 0) {
            // Got a completion
            
            // ===== HANDLE RNR ERROR WITH RETRY =====
            if (wc.status == IBV_WC_RNR_RETRY_EXC_ERR) {
                std::cout << "⚠️  RNR Retry Exceeded (attempt " << (rnr_retry_count + 1) 
                          << "/" << max_rnr_retries << ")\n";
                std::cout << "    Server hasn't posted RECV yet. Reposting...\n";
                
                rnr_retry_count++;
                if (rnr_retry_count >= max_rnr_retries) {
                    std::cerr << "❌ RNR retries exhausted\n";
                    return -1;
                }

                // Clear the CQ and repost RECV
                memset(rctx->recv_control_buffer, 0, sizeof(ReadyMessage));
                
                if (post_recv_control(rctx) < 0) {
                    std::cerr << "❌ Failed to repost RECV\n";
                    return -1;
                }

                std::cout << "    Reposted RECV buffer, waiting for server...\n";
                
                // Continue polling
                usleep(500000);  // Wait 500ms before polling again
                continue;
            }

            // ===== HANDLE OTHER ERRORS =====
            if (wc.status != IBV_WC_SUCCESS) {
                std::cerr << "❌ RECV completion failed with status: " << wc.status 
                          << " (" << wc_status_to_string((enum ibv_wc_status)wc.status) << ")\n";
                return -1;
            }

            // ===== SUCCESS: Got RECV completion =====
            if (wc.opcode == IBV_WC_RECV) {
                std::cout << "✓ Received READY message (" << wc.byte_len << " bytes)\n";
                return 1;
            }
        }

        // ===== CHECK TIMEOUT =====
        auto now = std::chrono::high_resolution_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - start);
        if (elapsed.count() > timeout_ms) {
            std::cerr << "❌ Timeout waiting for READY message (waited " << timeout_ms << "ms)\n";
            return 0;
        }

        usleep(100);
    }
}

/**
 * Post a SEND work request for file data
 * buf: pointer to data to send
 * length: number of bytes to send
 * wr_id: work request ID for tracking
 */
int post_send(RDMAContext *rctx, char *buf, uint32_t length, uint32_t wr_id) {
    if (!buf || length == 0) {
        std::cerr << "❌ Invalid send parameters\n";
        return -1;
    }

    ibv_sge sge = {};
    sge.addr = (uintptr_t)buf;
    sge.length = length;
    sge.lkey = rctx->send_mr->lkey;

    ibv_send_wr wr = {};
    wr.wr_id = wr_id;
    wr.opcode = IBV_WR_SEND;
    wr.sg_list = &sge;
    wr.num_sge = 1;
    wr.send_flags = IBV_SEND_SIGNALED;  // Request completion notification

    ibv_send_wr *bad_wr;
    if (ibv_post_send(rctx->qp, &wr, &bad_wr)) {
        std::cerr << "❌ Failed to post SEND\n";
        return -1;
    }
    return 0;
}

/**
 * Poll CQ for a SEND completion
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
                std::cerr << "❌ SEND completion failed with status: " << wc.status 
                          << " (" << wc_status_to_string((enum ibv_wc_status)wc.status) << ")\n";
                return -1;
            }

            if (wc.opcode == IBV_WC_SEND) {
                return 1;  // SEND completed successfully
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

// ==================== FILE TRANSFER ====================

/**
 * Send file header to server
 * Header contains: filesize, filename_length, filename
 */
int send_header(RDMAContext *rctx, const std::string &filename, uint64_t filesize) {
    FileHeader header = {};
    header.filesize = filesize;
    header.filename_len = filename.length();
    strncpy(header.filename, filename.c_str(), 255);

    // Copy header to send buffer
    memcpy(rctx->send_buffer, &header, sizeof(FileHeader));

    std::cout << "📁 Sending file header...\n";
    std::cout << "   Filename: " << filename << "\n";
    std::cout << "   File size: " << filesize << " bytes\n";

    // Post SEND for header
    if (post_send(rctx, rctx->send_buffer, sizeof(FileHeader), 1) < 0) {
        return -1;
    }

    // Wait for SEND completion
    if (poll_for_send_completion(rctx, 5000) <= 0) {
        std::cerr << "❌ Failed to send header\n";
        return -1;
    }

    std::cout << "✓ Header sent successfully!\n\n";
    return 0;
}

/**
 * Send file data in chunks
 */
int send_file_data(RDMAContext *rctx, const std::string &filename) {
    std::ifstream infile(filename, std::ios::binary);
    if (!infile) {
        std::cerr << "❌ Failed to open file: " << filename << "\n";
        return -1;
    }

    // Get file size
    infile.seekg(0, std::ios::end);
    uint64_t filesize = infile.tellg();
    infile.seekg(0, std::ios::beg);

    if (filesize == 0) {
        std::cerr << "❌ File is empty\n";
        infile.close();
        return -1;
    }

    // Send header first
    if (send_header(rctx, filename, filesize) < 0) {
        infile.close();
        return -1;
    }

    // Send file data in chunks
    uint64_t bytes_sent = 0;
    auto start_time = std::chrono::high_resolution_clock::now();

    std::cout << "📤 Sending file data...\n";

    while (bytes_sent < filesize) {
        uint32_t chunk_size = std::min((uint64_t)CHUNK_SIZE, filesize - bytes_sent);
        
        infile.read(rctx->send_buffer, chunk_size);
        if ((uint32_t)infile.gcount() != chunk_size) {
            std::cerr << "❌ Failed to read file chunk\n";
            infile.close();
            return -1;
        }

        // Post SEND for this chunk
        if (post_send(rctx, rctx->send_buffer, chunk_size, 2) < 0) {
            infile.close();
            return -1;
        }

        // Wait for SEND completion
        if (poll_for_send_completion(rctx, 5000) <= 0) {
            std::cerr << "❌ Failed to send chunk at offset " << bytes_sent << "\n";
            infile.close();
            return -1;
        }

        bytes_sent += chunk_size;
        std::cout << "  [SEND] " << bytes_sent << "/" << filesize << " bytes ("
                  << (100.0 * bytes_sent / filesize) << "%)\n";
    }

    infile.close();

    // Send DONE message
    std::cout << "\n📤 Sending DONE message...\n";
    DoneMessage done_msg = {};
    done_msg.magic = 0xCAFEBABE;
    done_msg.total_bytes = filesize;
    
    memcpy(rctx->send_buffer, &done_msg, sizeof(DoneMessage));
    
    if (post_send(rctx, rctx->send_buffer, sizeof(DoneMessage), 3) < 0) {
        return -1;
    }

    if (poll_for_send_completion(rctx, 5000) <= 0) {
        std::cerr << "❌ Failed to send DONE message\n";
        return -1;
    }

    std::cout << "✓ DONE message sent!\n";

    auto end_time = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time);
    
    if (duration.count() > 0) {
        double throughput = (double)filesize / (1024 * 1024) / (duration.count() / 1000.0);
        std::cout << "\n✅ File transfer complete!\n";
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
    
    if (rctx->send_mr) {
        ibv_dereg_mr(rctx->send_mr);
    }
    
    if (rctx->recv_control_mr) {
        ibv_dereg_mr(rctx->recv_control_mr);
    }
    
    if (rctx->send_buffer) {
        delete[] rctx->send_buffer;
    }
    
    if (rctx->recv_control_buffer) {
        delete[] rctx->recv_control_buffer;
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

int main(int argc, char *argv[]) {
    if (argc < 2) {
        std::cerr << "Usage: " << argv[0] << " <filename_to_send>\n";
        return 1;
    }

    std::cout << "\n" << std::string(60, '=') << "\n";
    std::cout << "     RDMA FILE TRANSFER CLIENT (SEND/RECV)\n";
    std::cout << std::string(60, '=') << "\n\n";

    // Initialize RDMA
    RDMAContext *rctx = init_rdma();
    if (!rctx) {
        std::cerr << "❌ RDMA initialization failed\n";
        return 1;
    }

    // Pre-post RECV for READY message BEFORE connecting
    std::cout << "\n✓ Pre-posting RECV buffer for READY message...\n";
    if (post_recv_control(rctx) < 0) {
        cleanup_rdma(rctx);
        return 1;
    }

    // Exchange connection info with server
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

    // ========== CRITICAL: WAIT FOR SERVER READY MESSAGE ==========
    // WITH RETRY LOGIC FOR RNR ERRORS
    std::cout << "\n⏳ Waiting for server's READY message...\n";
    std::cout << "   (Server should pre-post RECVs before sending READY)\n";
    std::cout << "   (If RNR errors occur, will retry automatically)\n";
    
    int ready_result = poll_for_recv_completion_with_retry(rctx, 30000);  // 30 second timeout with retry
    if (ready_result <= 0) {
        std::cerr << "❌ Did not receive READY message from server\n";
        cleanup_rdma(rctx);
        return 1;
    }

    // Verify READY message
    ReadyMessage *ready_msg = (ReadyMessage *)rctx->recv_control_buffer;
    if (ready_msg->magic != 0xDEADBEEF) {
        std::cerr << "❌ Invalid READY message magic: 0x" << std::hex << ready_msg->magic << std::dec << "\n";
        cleanup_rdma(rctx);
        return 1;
    }

    std::cout << "✅ Server is READY! Proceeding with file transfer...\n";

    // Now send the file
    if (send_file_data(rctx, argv[1]) < 0) {
        cleanup_rdma(rctx);
        return 1;
    }

    // Give server time to finish
    sleep(2);

    // Cleanup
    cleanup_rdma(rctx);
    std::cout << "\n✓ Cleanup complete. Exiting.\n";
    return 0;
}