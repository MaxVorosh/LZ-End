#include "zstd_block_compressor.hpp"

#include <algorithm>

#include "zstd.h"

namespace zstd_block {

Result Compress(const std::vector<uint8_t>& text, std::size_t block_size) {
  if (block_size == 0) block_size = kDefaultBlockSize;

  Result result;
  result.block_size = block_size;

  const std::size_t n = text.size();
  std::size_t offset = 0;
  while (offset < n) {
    const std::size_t chunk = std::min(block_size, n - offset);
    const uint8_t* src = text.data() + offset;

    const std::size_t bound = ZSTD_compressBound(chunk);
    std::vector<uint8_t> dst(bound);
    const std::size_t csize = ZSTD_compress(
        dst.data(), dst.size(), src, chunk, ZSTD_CLEVEL_DEFAULT);
    if (ZSTD_isError(csize)) {
      // On error, store an empty block and keep going.
      dst.clear();
      result.blocks.push_back(std::move(dst));
      offset += chunk;
      continue;
    }

    dst.resize(csize);
    result.total_compressed += csize;
    result.blocks.push_back(std::move(dst));
    offset += chunk;
  }

  return result;
}

}  // namespace zstd_block