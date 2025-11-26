#ifndef COMMON_H
#define COMMON_H

#include <cstdint>
#include <string>

// Network defaults
static const uint16_t DEFAULT_PORT = 5000;
static const int BACKLOG = 128;

// Protocol messages
struct Handshake {
    uint64_t total_size;    // total bytes to send
    uint32_t chunk_size;    // bytes per chunk
    uint32_t window_size;   // number of in-flight chunks
    uint32_t signaled_ratio;// ack every N chunks
};

// Server -> Client ack message: last received chunk index (0-based)
struct Ack {
    uint64_t last_chunk_idx;
};

#endif // COMMON_H
