#include "dmrpsync/mi_reassembler.hpp"

namespace dmrpsync {

void MiReassembler::reset() {
    for (unsigned i = 0; i < MI_SHARD_COUNT; ++i) {
        have_[i] = false;
        shards_[i] = 0;
    }
    epochSet_ = false;
    epoch_ = 0;
    count_ = 0;
}

Status MiReassembler::feed(const EmbFragment& fragment, uint32_t& miOut,
                           bool& complete) {
    miOut = 0;
    complete = false;

    if (fragment.index >= MI_SHARD_COUNT || fragment.total != MI_SHARD_COUNT) {
        return Status::failure(Error::FragmentBounds,
                               "invalid MI shard index/total");
    }

    if (!epochSet_) {
        epochSet_ = true;
        epoch_ = fragment.superframeSeq;
    } else if (fragment.superframeSeq != epoch_) {
        // Fragments from different superframes were interleaved; discard the
        // incomplete window and restart on the new epoch.
        reset();
        epochSet_ = true;
        epoch_ = fragment.superframeSeq;
        have_[fragment.index] = true;
        shards_[fragment.index] = fragment.miShard;
        count_ = 1;
        return Status::failure(Error::FragmentEpoch,
                               "MI shards belong to different superframes");
    }

    if (have_[fragment.index]) {
        if (shards_[fragment.index] != fragment.miShard) {
            return Status::failure(Error::FragmentEpoch,
                                   "conflicting duplicate MI shard");
        }
        return Status::success();
    }

    have_[fragment.index] = true;
    shards_[fragment.index] = fragment.miShard;
    ++count_;

    if (count_ == MI_SHARD_COUNT) {
        uint8_t ordered[MI_SHARD_COUNT];
        for (unsigned i = 0; i < MI_SHARD_COUNT; ++i) {
            ordered[i] = shards_[i];
        }
        miOut = EmbFragment::reassemble(ordered);
        complete = true;
        reset();
    }
    return Status::success();
}

Status MiReassembler::feedRaw(const uint8_t* data, size_t length,
                              uint32_t& miOut, bool& complete) {
    EmbFragment fragment;
    Status status = EmbFragment::parse(data, length, fragment);
    if (!status.ok()) {
        return status;
    }
    return feed(fragment, miOut, complete);
}

bool MiReassembler::hasPartialSet() const {
    return count_ > 0 && count_ < MI_SHARD_COUNT;
}

uint32_t MiReassembler::currentEpoch() const {
    return epoch_;
}

unsigned MiReassembler::collectedCount() const {
    return count_;
}

} // namespace dmrpsync
