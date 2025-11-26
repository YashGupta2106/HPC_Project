#ifndef COMPRESS_H
#define COMPRESS_H

#include <vector>
#include <cstddef>

// Compresses data using zlib.
// Returns a vector containing the compressed data.
std::vector<char> compress_data(const char* data, size_t size);

// Decompresses data using zlib.
// Returns a vector containing the decompressed data.
// original_size is needed to allocate the output buffer.
std::vector<char> decompress_data(const char* data, size_t size, size_t original_size);

#endif // COMPRESS_H
