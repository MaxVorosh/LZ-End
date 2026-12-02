#include "utils/bit_writer.hpp"

#include <algorithm>

void BitWriter::writeBit(int v) {
  bits_ = (bits_ << 1) | v;
  ++position_;
  if (position_ >= 8) {
    flush();
  }
}

void BitWriter::writeBits(int v, int count) {
  if (count <= 0) return;
  v &= (count >= 32) ? 0xFFFFFFFFu : ((1u << count) - 1u);
  while (count > 0) {
    int chunk = std::min(count, 8);
    bits_ = (bits_ << chunk) | ((v >> (count - chunk)) & ((1 << chunk) - 1));
    position_ += chunk;
    count -= chunk;
    if (position_ >= 8) {
      flush();
    }
  }
}

void BitWriter::flush() {
  while (position_ >= 8) {
    position_ -= 8;
    if (capacity_ > 0 && bytes_written_ >= capacity_) {
      break;
    }
    *current_ = (bits_ >> position_) & 0xFF;
    ++current_;
    ++bytes_written_;
  }
}

int BitWriter::finish() {
  flush();
  if (position_ > 0) {
    int chunk = 8 - position_ % 8;
    writeBits(0, chunk);
  }
  return bytes_written_;
}