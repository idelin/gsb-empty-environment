#include "ddp_comm/partition.hpp"

#include <algorithm>
#include <stdexcept>

namespace ddp {

Partition makePartition(std::size_t length, int ranks, std::size_t chunkSize) {
    if (ranks <= 0) {
        throw DdpError("makePartition: ranks must be positive");
    }
    if (chunkSize == 0) {
        throw DdpError("makePartition: chunkSize must be positive");
    }

    Partition partition;
    partition.length = length;
    partition.shardCount = ranks;
    partition.chunkSize = chunkSize;
    partition.shardBegin.assign(static_cast<std::size_t>(ranks) + 1, 0);
    partition.shardBlockBegin.assign(static_cast<std::size_t>(ranks) + 1, 0);

    const std::size_t base = length / static_cast<std::size_t>(ranks);
    const std::size_t remainder = length % static_cast<std::size_t>(ranks);

    std::size_t cursor = 0;
    for (int shard = 0; shard < ranks; ++shard) {
        const std::size_t shardSize =
            base + (static_cast<std::size_t>(shard) < remainder ? 1u : 0u);
        const std::size_t begin = cursor;
        const std::size_t end = cursor + shardSize;
        partition.shardBegin[static_cast<std::size_t>(shard)] = begin;
        partition.shardBlockBegin[static_cast<std::size_t>(shard)] =
            static_cast<int>(partition.blocks.size());

        for (std::size_t offset = begin; offset < end; offset += chunkSize) {
            const std::size_t blockEnd = std::min(end, offset + chunkSize);
            Block block;
            block.id = static_cast<int>(partition.blocks.size());
            block.home = shard;
            block.begin = offset;
            block.end = blockEnd;
            partition.blocks.push_back(block);
        }
        cursor = end;
    }
    partition.shardBegin[static_cast<std::size_t>(ranks)] = length;
    partition.shardBlockBegin[static_cast<std::size_t>(ranks)] =
        static_cast<int>(partition.blocks.size());
    return partition;
}

std::vector<std::vector<Float>> splitTensor(const Partition& partition,
                                            const std::vector<Float>& input) {
    if (input.size() != partition.length) {
        throw DdpError("splitTensor: input length does not match partition length");
    }
    std::vector<std::vector<Float>> blocks(partition.blocks.size());
    for (const Block& block : partition.blocks) {
        blocks[static_cast<std::size_t>(block.id)].assign(
            input.begin() + static_cast<std::ptrdiff_t>(block.begin),
            input.begin() + static_cast<std::ptrdiff_t>(block.end));
    }
    return blocks;
}

std::vector<Float> assembleTensor(const Partition& partition,
                                 const std::vector<std::vector<Float>>& blocks) {
    std::vector<Float> output(partition.length, Float{0});
    if (blocks.size() != partition.blocks.size()) {
        throw DdpError("assembleTensor: block count mismatch");
    }
    for (const Block& block : partition.blocks) {
        const auto& source = blocks[static_cast<std::size_t>(block.id)];
        if (source.size() != block.length()) {
            throw DdpError("assembleTensor: block length mismatch");
        }
        std::copy(source.begin(), source.end(),
                  output.begin() + static_cast<std::ptrdiff_t>(block.begin));
    }
    return output;
}

}  // namespace ddp
