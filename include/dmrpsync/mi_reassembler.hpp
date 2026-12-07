#pragma once

#include <cstdint>

#include "dmrpsync/common.hpp"
#include "dmrpsync/emb_fragment.hpp"

namespace dmrpsync {

// Collects the four consecutive EMB/LC MI shards of one superframe. Shards
// may arrive in any order; duplicate identical shards are tolerated while
// conflicting shards or mixed superframe epochs are rejected. When the full
// set is collected, `complete` is set and the reassembled MI is returned.
class MiReassembler {
public:
    void reset();

    // Feed a parsed fragment. On success with a complete set, `miOut` holds
    // the recovered 32-bit MI and `complete` is true; the assembly window is
    // then cleared for the next superframe.
    Status feed(const EmbFragment& fragment, uint32_t& miOut, bool& complete);

    // Parse raw wire bytes and feed them in one step.
    Status feedRaw(const uint8_t* data, size_t length,
                   uint32_t& miOut, bool& complete);

    bool hasPartialSet() const;
    uint32_t currentEpoch() const;
    unsigned collectedCount() const;

private:
    bool have_[MI_SHARD_COUNT] = {};
    uint8_t shards_[MI_SHARD_COUNT] = {};
    bool epochSet_ = false;
    uint32_t epoch_ = 0;
    unsigned count_ = 0;
};

} // namespace dmrpsync
