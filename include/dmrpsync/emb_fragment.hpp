#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "dmrpsync/common.hpp"

namespace dmrpsync {

// One EMB/LC embedded-signalling fragment carrying a single octet of the
// rolling 32-bit MI for a voice superframe. Four consecutive fragments
// (index 0..3) reassemble one MI; they are spread across the superframe's
// embedded signalling opportunities so a late-joining receiver can recover
// the current MI from a consecutive run.
//
// Wire layout (9 octets, big-endian):
//   offset  size  field
//   0       1     tag = 0xE1 (EMB/LC MI fragment)
//   1       1     info: high nibble = total shards (4), low nibble = index
//   2       1     MI shard octet
//   3       4     superframe sequence number
//   7       2     CRC-16/CCITT-FALSE over octets [0, 7)
struct EmbFragment {
    static constexpr size_t WIRE_SIZE = 9;
    static constexpr uint8_t TAG = 0xE1;
    static constexpr uint8_t SHARD_TOTAL = MI_SHARD_COUNT;

    uint8_t index = 0;
    uint8_t total = SHARD_TOTAL;
    uint8_t miShard = 0;
    uint32_t superframeSeq = 0;
    uint16_t crc = 0;

    Bytes serialize() const;

    // Length, tag, index/total bounds and CRC-16 validation.
    static Status parse(const uint8_t* data, size_t length, EmbFragment& out);

    // Extract shard `index` (0 = most significant octet) of a 32-bit MI.
    static uint8_t shardOf(uint32_t mi, uint8_t index);

    // Reassemble four ordered shard octets into the big-endian MI.
    static uint32_t reassemble(const std::array<uint8_t, MI_SHARD_COUNT>& shards);
    static uint32_t reassemble(const uint8_t shards[MI_SHARD_COUNT]);
};

} // namespace dmrpsync
