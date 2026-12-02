#include "utils/bit_vector.hpp"

#include <cmath>
#include <iostream>

BitVector::BitVector(SimpleBitVector&& data) : bv(data.getSize()), data_(data.getSize()),
    block_size_(1), superblock_size_(1) {
    int size = data.getSize();
    
    // Number of elements
    bv.write(size, 64); 
    if (size == 0) {
        bv.finish();
        data_.finish();
        return;
    }

    int log = log2(size) + 1;
    block_size_ = log / 2;
    superblock_size_ = log * log / 2;
    if (block_size_ < 1) block_size_ = 1;
    if (superblock_size_ < block_size_) superblock_size_ = block_size_;

    // Cumulative prefix counts.  superblocks[sb] holds the number of set bits
    // before superblock sb; blocks[mb] holds the number of set bits before block
    // mb relative to the start of its superblock.  The position counters reset at
    // every boundary, while the running totals accumulate.
    superblocks.reserve((size + superblock_size_ - 1) / superblock_size_ + 1);
    blocks.reserve((size + block_size_ - 1) / block_size_ + 1);
    superblocks.push_back(0);
    blocks.push_back(0);

    int global_ones = 0;
    for (int idx = 0; idx < size; ++idx) {
        if (idx != 0 && idx % superblock_size_ == 0) {
            superblocks.push_back(global_ones);
        }
        if (idx != 0 && idx % block_size_ == 0) {
            blocks.push_back(global_ones - superblocks[idx / superblock_size_]);
        }
        global_ones += (data.get_byte(idx / 8) >> (7 - idx % 8)) % 2;
    }
    if (size % superblock_size_ == 0) {
        superblocks.push_back(global_ones);
    }
    if (size % block_size_ == 0) {
        blocks.push_back(global_ones - superblocks[size / superblock_size_]);
    }

    // Original data
    int byte_cnt = 0;
    for (int i = 0; i < size; i += 8) {
        int chunk = (i + 8 > size) ? size - i : 8;
        uint8_t byte = data.get_byte(byte_cnt);
        if (chunk < 8) byte >>= (8 - chunk);
        data_.write(byte, chunk);
        byte_cnt++;
    }
    bv.finish();
    data_.finish();
}

int BitVector::rank(int i, int bit) const {
    int size = (int)data_.getSize();
    if (i > size) i = size;
    if (i <= 0) return 0;
    int byte = i / 8;
    int in_byte_shift = i % 8;
    int in_block_shift = i % block_size_;
    int sb = i / superblock_size_;
    int mb = i / block_size_;
    int mask = (1 << in_block_shift) - 1;
    int double_byte = (data_.get_byte(byte) << 8) + data_.get_byte(byte + 1);
    int shift = 16 - in_byte_shift - block_size_ + 1;
    int chunk = (double_byte >> shift) & mask;
    int ans = superblocks[sb] + blocks[mb] + __builtin_popcount(chunk);
    if (bit == 0) {
        return i - ans;
    }
    return ans;
}