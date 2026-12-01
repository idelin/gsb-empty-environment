#pragma once

#include <cstddef>
#include <vector>

#include "ddp_comm/types.hpp"

namespace ddp {

// A micro-block is a contiguous slice of the global element range.
// Blocks never cross the boundary of an N-way rank shard, so every block
// carries a stable "home" shard used by the ring schedule.
struct Block {
    int id = -1;
    int home = -1;          // shard index in [0, shardCount)
    std::size_t begin = 0;  // first global element (inclusive)
    std::size_t end = 0;    // one past the last global element

    std::size_t length() const noexcept { return end - begin; }
    std::size_t byteSize() const noexcept { return length() * sizeof(Float); }
};

struct Partition {
    std::size_t length = 0;      // tensor length shared by every rank
    int shardCount = 0;          // number of rank shards (world size)
    std::size_t chunkSize = 0;   // fixed micro-block target size in elements

    std::vector<std::size_t> shardBegin;  // size shardCount + 1
    std::vector<int> shardBlockBegin;     // size shardCount + 1, block ids
    std::vector<Block> blocks;

    int blockCount() const noexcept { return static_cast<int>(blocks.size()); }
    int shardBlockCount(int shard) const noexcept {
        return shardBlockBegin[static_cast<std::size_t>(shard + 1)] -
               shardBlockBegin[static_cast<std::size_t>(shard)];
    }
};

// Split [0, length) into `ranks` balanced contiguous shards (the first
// `length % ranks` shards receive one extra element), then split every
// shard into fixed-size micro-blocks of at most `chunkSize` elements.
//
// length == 0 yields an empty partition (zero blocks); chunkSize must be
// positive.
Partition makePartition(std::size_t length, int ranks, std::size_t chunkSize);

// Assemble a full tensor from per-block accumulator buffers.
std::vector<Float> assembleTensor(const Partition& partition,
                                 const std::vector<std::vector<Float>>& blocks);

// Fill per-block buffers from one rank's full input tensor.
std::vector<std::vector<Float>> splitTensor(const Partition& partition,
                                            const std::vector<Float>& input);

}  // namespace ddp
