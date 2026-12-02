#pragma once

#include <cstdint>

class BitWriter {
public:
  BitWriter() : start_(nullptr), current_(nullptr), capacity_(0) {}

  BitWriter(uint8_t* buffer, uint32_t capacity = 0)
    : start_(buffer),
      current_(buffer),
      capacity_(capacity) {
  }

  // Write a single bit.
  void writeBit(int v);

  // Write a number of bits.
  void writeBits(int v, int count);

  int finish();

  void update_ptr(uint8_t* new_ptr, uint32_t new_capacity = 0) {
    current_ = new_ptr + (current_ - start_);
    start_ = new_ptr;
    capacity_ = new_capacity;
  }

private:
  // Write accumulated bits to buffer.
  void flush();

  uint8_t* start_;
  uint8_t* current_;
  uint32_t capacity_;
  uint32_t bits_ = 0;
  int position_ = 0;
  int bytes_written_ = 0;
};