#ifndef RDMA_COMMON_H
#define RDMA_COMMON_H

#include <infiniband/verbs.h>
#include <iostream>
#include <cstring>
#include <string>
#include <vector>
#include <thread>
#include <chrono>
#include <atomic>
#include <mutex>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <netinet/in.h>

// Default port for TCP connection exchange
#define TCP_PORT 12345

// Structure to exchange RDMA connection information
struct ExchangeData {
    uint32_t qp_num;
    uint16_t lid;
    uint8_t gid[16];
} __attribute__((packed));

// Control messages
enum ControlMsgType : uint32_t {
    MSG_READY = 1,
    MSG_DONE = 2
};

struct ControlMsg {
    ControlMsgType type;
    uint64_t data; // Optional data (e.g., total bytes sent)
} __attribute__((packed));

// Helper to get error string
static const char* wc_status_to_string(enum ibv_wc_status status) {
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

#endif // RDMA_COMMON_H
