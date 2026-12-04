#pragma once
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "xlog/ail.hpp"
#include "xlog/cil.hpp"
#include "xlog/circular_log.hpp"
#include "xlog/types.hpp"

namespace xlog {

struct Options {
    std::size_t ring_capacity_bytes{1 << 20};   // 1 MiB default log ring
    std::size_t cil_push_threshold_bytes{4096}; // push when CIL exceeds this
    std::size_t flush_batch_bytes{4096};        // proactive batch granularity
};

struct Stats {
    std::uint64_t total_commits{0};
    std::uint64_t total_merges{0};
    std::uint64_t checkpoints_pushed{0};
    std::uint64_t writebacks{0};
    std::uint64_t writeback_failures{0};
    std::uint64_t full_wait_events{0};
    std::size_t cil_reserved_bytes{0};
    std::size_t ring_used_bytes{0};
    std::size_t ail_entry_count{0};
    std::size_t ail_object_count{0};
    std::size_t queued_contexts{0};
    Lsn tail_lsn{kInvalidLsn};
    Lsn last_commit_lsn{kInvalidLsn};
};

// Embeddable CIL + AIL transaction scheduler. All public methods are
// thread-safe. The supplied WritebackSink is invoked from the flush thread
// (or from explicit flush*() calls) to persist objects to primary storage.
class LogManager {
public:
    LogManager(Options options, WritebackSink sink);
    ~LogManager();

    LogManager(const LogManager&) = delete;
    LogManager& operator=(const LogManager&) = delete;

    // Applies one transaction to the live CIL context. Returns false only
    // after shutdown or if the payload exceeds ring capacity.
    bool commit(Transaction transaction);

    // Force-log: freezes and pushes the current CIL (if non-empty) and blocks
    // until its checkpoint is on the ring with a commit_lsn assigned.
    bool forceSync();

    // Deterministic writeback entry points for embedders/tests.
    Lsn flushObject(ObjectId object_id);
    Lsn flushOldest();

    Lsn tailLsn();
    Lsn lastCommitLsn();
    Stats stats();

    void stop();

private:
    void pushLoop();
    void flushLoop();
    void pushContext(const std::shared_ptr<CilContext>& context);
    void publishCheckpoint(const std::shared_ptr<CilContext>& context,
                           Lsn commit_lsn);
    void reclaimLocked(Lsn target_lsn);
    std::size_t reservedBytesLocked() const;

    Options options_;
    WritebackSink sink_;

    mutable std::mutex mutex_;
    std::condition_variable push_cv_;
    std::condition_variable flush_cv_;

    CircularLog ring_;
    CommittedItemList cil_;
    ActiveItemList ail_;

    std::deque<std::shared_ptr<CilContext>> push_queue_;
    std::map<ObjectId, std::vector<std::uint8_t>> latest_payload_;

    Lsn next_lsn_{1};
    Lsn tail_lsn_{kInvalidLsn};
    Lsn last_commit_lsn_{kInvalidLsn};
    std::uint64_t full_wait_events_{0};
    std::uint64_t total_commits_{0};
    std::uint64_t total_merges_{0};
    std::uint64_t checkpoints_pushed_{0};
    std::uint64_t writebacks_{0};
    std::uint64_t writeback_failures_{0};
    std::size_t pending_push_bytes_{0};

    bool stopping_{false};
    std::thread push_thread_;
    std::thread flush_thread_;
};

}  // namespace xlog
