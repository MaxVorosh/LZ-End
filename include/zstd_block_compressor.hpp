#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Splits a text into fixed-size blocks and compresses each block with zstd.
namespace zstd_block {

constexpr std::size_t kDefaultBlockSize = 8192;  // 8 KiB

struct Result {
  // Compressed representation of every block, in order.
  std::vector<std::vector<uint8_t>> blocks;
  // Sum of the compressed block sizes, in bytes.
  std::size_t total_compressed = 0;
  // Block size that was used.
  std::size_t block_size = kDefaultBlockSize;
};

// Compresses `text` block by block.  Each block is compressed independently
// with zstd (default compression level).  An empty input yields no blocks.
Result Compress(const std::vector<uint8_t>& text,
                std::size_t block_size = kDefaultBlockSize);

}  // namespace zstd_block