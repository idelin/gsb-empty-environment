#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "xlog/types.hpp"

namespace xlog {

// On-log record markers. A checkpoint occupies one contiguous ring reservation
// and consists of a START record, per-object item records, then a COMMIT record
// carrying the same commit_lsn (XFS-style start/commit checkpoint framing).
inline constexpr std::uint32_t kRecordStartMagic = 0x584c5331u;  // 'XLS1'
inline constexpr std::uint32_t kRecordCommitMagic = 0x584c4332u; // 'XLS2'
inline constexpr std::uint32_t kRecordTypeStart = 1u;
inline constexpr std::uint32_t kRecordTypeCommit = 2u;

// Fixed-width, manually serialized headers (no packed structs, portable).
//   checkpoint header: u32 magic | u32 type | u64 commit_lsn |
//                      u64 sequence | u32 item_count | u32 payload_bytes
inline constexpr std::size_t kCheckpointHeaderSize = 32;
//   item header: u64 object_id | u32 payload_size
inline constexpr std::size_t kItemHeaderSize = 12;

struct CilItemView {
    ObjectId object_id;
    const std::vector<std::uint8_t>* payload;
};

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value);
void appendU64(std::vector<std::uint8_t>& out, std::uint64_t value);
std::uint32_t readU32(const std::uint8_t* at);
std::uint64_t readU64(const std::uint8_t* at);

// Serializes one checkpoint: START header, items, COMMIT header.
std::vector<std::uint8_t> buildCheckpointBlock(
    Lsn commit_lsn, std::uint64_t sequence,
    const std::vector<CilItemView>& items);

}  // namespace xlog
