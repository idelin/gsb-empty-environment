#include <cstddef>
#include <vector>

#include "ddp_comm/ddp_comm.hpp"
#include "test_framework.hpp"

using namespace ddp;

TEST_CASE(partition_balanced_remainder) {
    const Partition partition = makePartition(10, 3, 3);
    CHECK_EQ(partition.length, 10U);
    CHECK_EQ(partition.shardCount, 3);
    // base = 3, remainder = 1 -> shard sizes [4, 3, 3].
    CHECK_EQ(partition.shardBegin[1] - partition.shardBegin[0], 4U);
    CHECK_EQ(partition.shardBegin[2] - partition.shardBegin[1], 3U);
    CHECK_EQ(partition.shardBegin[3] - partition.shardBegin[2], 3U);

    CHECK_EQ(partition.blockCount(), 4);
    CHECK_EQ(partition.blocks[0].begin, 0U);
    CHECK_EQ(partition.blocks[0].end, 3U);
    CHECK_EQ(partition.blocks[0].home, 0);
    CHECK_EQ(partition.blocks[1].begin, 3U);
    CHECK_EQ(partition.blocks[1].end, 4U);
    CHECK_EQ(partition.blocks[1].home, 0);
    CHECK_EQ(partition.blocks[2].begin, 4U);
    CHECK_EQ(partition.blocks[2].end, 7U);
    CHECK_EQ(partition.blocks[2].home, 1);
    CHECK_EQ(partition.blocks[3].begin, 7U);
    CHECK_EQ(partition.blocks[3].end, 10U);
    CHECK_EQ(partition.blocks[3].home, 2);

    CHECK_EQ(partition.shardBlockCount(0), 2);
    CHECK_EQ(partition.shardBlockCount(1), 1);
    CHECK_EQ(partition.shardBlockCount(2), 1);

    // Blocks tile the whole range without gaps or overlap.
    std::size_t cursor = 0;
    for (const Block& block : partition.blocks) {
        CHECK_EQ(block.begin, cursor);
        CHECK(block.length() <= partition.chunkSize);
        cursor = block.end;
    }
    CHECK_EQ(cursor, 10U);
}

TEST_CASE(partition_divisible_into_exact_chunks) {
    const Partition partition = makePartition(16, 4, 4);
    // Each rank shard is exactly one chunk of 4 elements.
    CHECK_EQ(partition.blockCount(), 4);
    for (int shard = 0; shard < 4; ++shard) {
        CHECK_EQ(partition.shardBlockCount(shard), 1);
        const Block& block = partition.blocks[static_cast<std::size_t>(shard)];
        CHECK_EQ(block.length(), 4U);
        CHECK_EQ(block.home, shard);
    }

    const Partition finelyChunked = makePartition(16, 4, 2);
    // Each 4-element shard splits into two 2-element blocks.
    CHECK_EQ(finelyChunked.blockCount(), 8);
    for (int shard = 0; shard < 4; ++shard) {
        CHECK_EQ(finelyChunked.shardBlockCount(shard), 2);
    }
}

TEST_CASE(partition_chunk_splits_shard) {
    const Partition partition = makePartition(5, 2, 2);
    // Shard sizes [3, 2]; chunk 2 splits the first shard into [0,2) and [2,3).
    CHECK_EQ(partition.blockCount(), 3);
    CHECK_EQ(partition.blocks[0].length(), 2U);
    CHECK_EQ(partition.blocks[1].length(), 1U);
    CHECK_EQ(partition.blocks[1].home, 0);
    CHECK_EQ(partition.blocks[2].length(), 2U);
    CHECK_EQ(partition.blocks[2].home, 1);
}

TEST_CASE(partition_zero_length_tensor) {
    const Partition partition = makePartition(0, 4, 16);
    CHECK_EQ(partition.length, 0U);
    CHECK_EQ(partition.blockCount(), 0);
    for (int shard = 0; shard <= 4; ++shard) {
        CHECK_EQ(partition.shardBegin[static_cast<std::size_t>(shard)], 0U);
        CHECK_EQ(partition.shardBlockBegin[static_cast<std::size_t>(shard)], 0);
    }
    const std::vector<Float> emptyInput;
    const auto split = splitTensor(partition, emptyInput);
    CHECK_EQ(split.size(), 0U);
    const auto assembled = assembleTensor(partition, split);
    CHECK_EQ(assembled.size(), 0U);
}

TEST_CASE(partition_chunk_larger_than_shard) {
    const Partition partition = makePartition(7, 3, 100000);
    CHECK_EQ(partition.blockCount(), 3);
    CHECK_EQ(partition.blocks[0].length(), 3U);  // [0,3)
    CHECK_EQ(partition.blocks[1].length(), 2U);  // [3,5)
    CHECK_EQ(partition.blocks[2].length(), 2U);  // [5,7)
}

TEST_CASE(partition_rejects_invalid_arguments) {
    CHECK_THROWS(makePartition(10, 0, 4), DdpError);
    CHECK_THROWS(makePartition(10, 3, 0), DdpError);
}

TEST_CASE(partition_split_and_assemble_roundtrip) {
    const std::size_t length = 123;
    const Partition partition = makePartition(length, 5, 7);
    std::vector<Float> input(length);
    for (std::size_t i = 0; i < length; ++i) {
        input[i] = static_cast<Float>(static_cast<int>(i) * 7 - 3);
    }
    const auto blocks = splitTensor(partition, input);
    CHECK_EQ(blocks.size(), static_cast<std::size_t>(partition.blockCount()));
    const auto rebuilt = assembleTensor(partition, blocks);
    CHECK(bitwiseEqual(rebuilt, input));
}
