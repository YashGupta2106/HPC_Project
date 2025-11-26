#include "compress.h"
#include <zlib.h>
#include <stdexcept>
#include <iostream>

std::vector<char> compress_data(const char* data, size_t size) {
    uLongf compressed_size = compressBound(size);
    std::vector<char> buffer(compressed_size);

    if (compress((Bytef*)buffer.data(), &compressed_size, (const Bytef*)data, size) != Z_OK) {
        throw std::runtime_error("Compression failed");
    }

    buffer.resize(compressed_size);
    return buffer;
}

std::vector<char> decompress_data(const char* data, size_t size, size_t original_size) {
    std::vector<char> buffer(original_size);
    uLongf dest_len = original_size;

    if (uncompress((Bytef*)buffer.data(), &dest_len, (const Bytef*)data, size) != Z_OK) {
        throw std::runtime_error("Decompression failed");
    }

    return buffer;
}
