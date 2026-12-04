#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "xlog/types.hpp"

namespace xlog {

// One dirty object accumulated inside a CIL context. Only a single payload
// copy survives regardless of how many transactions modified the object.
struct CilItem {
    ObjectId object_id{0};
    std::vector<std::uint8_t> payload;
    std::size_t reserved_bytes{0};
};

// A frozen CIL context awaiting (or undergoing) a single checkpoint push.
struct CilContext {
    std::uint64_t sequence{0};
    std::map<ObjectId, CilItem> items;
    std::size_t total_payload_bytes{0};
    std::size_t total_reserved_bytes{0};
    // Estimated on-log footprint of the eventual checkpoint: item headers plus
    // the single surviving payload per object. This drives push thresholds.
    std::size_t log_bytes{0};

    Lsn commit_lsn{kInvalidLsn};
    bool published{false};
    bool failed{false};
};

// Result of attaching a transaction to the live CIL context.
struct CommitResult {
    // Signed delta of the context's log reservation after in-place merge.
    // Negative values mean reservation was returned when a payload shrank.
    std::int64_t reservation_delta{0};
    bool merged{false};
    std::size_t context_reserved_bytes{0};
    std::size_t context_log_bytes{0};
    std::shared_ptr<CilContext> context;
};

// Committed Item List. This class is not internally synchronized; the owning
// LogManager serializes access with its own mutex.
class CommittedItemList {
public:
    explicit CommittedItemList(std::size_t push_threshold_bytes);

    // Applies one transaction to the live context, merging in place when the
    // object is already present in the current (not yet pushed) context.
    CommitResult commit(ObjectId object_id, std::vector<std::uint8_t> payload);

    // Atomically freezes the live context and opens a fresh one with the next
    // sequence number. Returns the frozen context (never null, possibly empty).
    std::shared_ptr<CilContext> freeze();

    std::shared_ptr<CilContext> liveContext() const { return live_; }
    std::uint64_t nextSequence() const { return next_sequence_; }

private:
    std::size_t threshold_;
    std::uint64_t next_sequence_{1};
    std::shared_ptr<CilContext> live_;
};

}  // namespace xlog
