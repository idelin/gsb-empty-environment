#include "xlog/record.hpp"

#include <cstring>

namespace xlog {

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
}

void appendU64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
}

std::uint32_t readU32(const std::uint8_t* at) {
    std::uint32_t value = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        value |= static_cast<std::uint32_t>(at[static_cast<std::size_t>(shift / 8)])
                 << shift;
    }
    return value;
}

std::uint64_t readU64(const std::uint8_t* at) {
    std::uint64_t value = 0;
    for (int shift = 0; shift < 64; shift += 8) {
        value |= static_cast<std::uint64_t>(at[static_cast<std::size_t>(shift / 8)])
                 << shift;
    }
    return value;
}

static void appendCheckpointHeader(std::vector<std::uint8_t>& out,
                                   std::uint32_t magic,
                                   std::uint32_t type, Lsn commit_lsn,
                                   std::uint64_t sequence,
                                   std::uint32_t item_count,
                                   std::uint32_t payload_bytes) {
    appendU32(out, magic);
    appendU32(out, type);
    appendU64(out, commit_lsn);
    appendU64(out, sequence);
    appendU32(out, item_count);
    appendU32(out, payload_bytes);
}

std::vector<std::uint8_t> buildCheckpointBlock(
    Lsn commit_lsn, std::uint64_t sequence,
    const std::vector<CilItemView>& items) {
    std::size_t payload_bytes = 0;
    for (const CilItemView& item : items) {
        payload_bytes += item.payload->size();
    }
    const std::size_t total =
        kCheckpointHeaderSize * 2 + items.size() * kItemHeaderSize + payload_bytes;

    std::vector<std::uint8_t> block;
    block.reserve(total);

    appendCheckpointHeader(block, kRecordStartMagic, kRecordTypeStart,
                           commit_lsn, sequence,
                           static_cast<std::uint32_t>(items.size()),
                           static_cast<std::uint32_t>(payload_bytes));
    for (const CilItemView& item : items) {
        appendU64(block, item.object_id);
        appendU32(block, static_cast<std::uint32_t>(item.payload->size()));
        block.insert(block.end(), item.payload->begin(), item.payload->end());
    }
    appendCheckpointHeader(block, kRecordCommitMagic, kRecordTypeCommit,
                           commit_lsn, sequence,
                           static_cast<std::uint32_t>(items.size()),
                           static_cast<std::uint32_t>(payload_bytes));
    return block;
}

}  // namespace xlog
