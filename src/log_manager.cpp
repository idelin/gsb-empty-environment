#include "xlog/log_manager.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

#include "xlog/record.hpp"

namespace xlog {

namespace {

constexpr auto kForceSyncTimeout = std::chrono::seconds(30);

std::vector<CilItemView> makeViews(
    const std::map<ObjectId, CilItem>& items) {
    std::vector<CilItemView> views;
    views.reserve(items.size());
    for (const auto& entry : items) {
        views.push_back(CilItemView{entry.first, &entry.second.payload});
    }
    return views;
}

}  // namespace

LogManager::LogManager(Options options, WritebackSink sink)
    : options_(options),
      sink_(std::move(sink)),
      ring_(options.ring_capacity_bytes),
      cil_(options.cil_push_threshold_bytes) {
    push_thread_ = std::thread(&LogManager::pushLoop, this);
    // The flush thread is the only ring-space reclaimer; it must run whenever
    // the ring could fill, otherwise a blocked push can never be awakened.
    flush_thread_ = std::thread(&LogManager::flushLoop, this);
}

LogManager::~LogManager() {
    stop();
}

void LogManager::stop() {
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (stopping_) {
            return;
        }
        stopping_ = true;
        push_cv_.notify_all();
        flush_cv_.notify_all();
    }
    ring_.stop();
    if (push_thread_.joinable()) {
        push_thread_.join();
    }
    if (flush_thread_.joinable()) {
        flush_thread_.join();
    }
}

bool LogManager::commit(Transaction transaction) {
    if (transaction.payload.size() > options_.ring_capacity_bytes) {
        return false;
    }

    const ObjectId object_id = transaction.object_id;
    std::vector<std::uint8_t> payload = std::move(transaction.payload);

    std::shared_ptr<CilContext> frozen;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (stopping_) {
            return false;
        }

        CommitResult result = cil_.commit(object_id, std::move(payload));
        ++total_commits_;
        if (result.merged) {
            ++total_merges_;
        }

        latest_payload_[object_id] =
            result.context->items.at(object_id).payload;

        // Threshold push: freeze atomically, the next CIL context gets the
        // next sequence number while new commits keep flowing into it.
        if (result.context_log_bytes >= options_.cil_push_threshold_bytes &&
            result.context == cil_.liveContext()) {
            frozen = cil_.freeze();
            push_queue_.push_back(frozen);
        }
    }

    if (frozen) {
        push_cv_.notify_one();
    }
    return true;
}

bool LogManager::forceSync() {
    std::shared_ptr<CilContext> frozen;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (stopping_) {
            return false;
        }
        if (cil_.liveContext()->items.empty()) {
            return true;
        }
        frozen = cil_.freeze();
        push_queue_.push_back(frozen);
    }
    push_cv_.notify_one();

    std::unique_lock<std::mutex> lock(mutex_);
    const bool completed = push_cv_.wait_for(
        lock, kForceSyncTimeout,
        [&frozen] { return frozen->published || frozen->failed; });
    return completed && !frozen->failed;
}

void LogManager::pushLoop() {
    for (;;) {
        std::shared_ptr<CilContext> context;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            push_cv_.wait(lock, [this] {
                return stopping_ || !push_queue_.empty();
            });
            if (stopping_ && push_queue_.empty()) {
                return;
            }
            context = push_queue_.front();
            push_queue_.pop_front();
        }
        pushContext(context);
    }
}

void LogManager::pushContext(
    const std::shared_ptr<CilContext>& context) {
    const std::vector<CilItemView> views = makeViews(context->items);
    std::vector<std::uint8_t> block =
        buildCheckpointBlock(kInvalidLsn, context->sequence, views);

    // Detect full-ring pressure without consuming space, then kick the flush
    // thread so it computes the precise reclaim target for this reservation.
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (!ring_.canReserve(block.size())) {
            pending_push_bytes_ = block.size();
            ++full_wait_events_;
            flush_cv_.notify_all();
        }
    }

    // Precise blocking: waits on the ring's condition variable until the
    // contiguous span is available; each AIL-driven reclaim wakes this call.
    const CircularLog::Reservation reservation = ring_.reserve(block.size());
    if (!reservation.ok) {
        std::lock_guard<std::mutex> guard(mutex_);
        context->failed = true;
        pending_push_bytes_ = 0;
        push_cv_.notify_all();
        flush_cv_.notify_all();
        return;
    }
    ring_.write(reservation.offset, block);

    Lsn commit_lsn;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        commit_lsn = next_lsn_++;
    }
    ring_.tagLatest(commit_lsn);
    publishCheckpoint(context, commit_lsn);
}

void LogManager::flushLoop() {
    for (;;) {
        std::unique_lock<std::mutex> lock(mutex_);
        flush_cv_.wait(lock, [this] {
            return stopping_ || !ail_.empty();
        });
        if (stopping_ && ail_.empty()) {
            return;
        }

        // If a push is blocked on ring space, batch-flush exactly up to the
        // target LSN that makes the pending reservation fit. Otherwise drain
        // progressively from the oldest AIL LSN.
        Lsn target_lsn;
        if (ring_.waiterCount() > 0 && pending_push_bytes_ > 0) {
            // Precise target: the smallest LSN whose reclaim makes the
            // blocked reservation fit, so the push thread is woken promptly.
            target_lsn = ring_.neededReclaimLsn(pending_push_bytes_);
            if (target_lsn == kInvalidLsn) {
                target_lsn = ail_.oldestLsn();
            }
        } else {
            // Proactive mode: batch a bounded LSN window per wake-up.
            const Lsn oldest = ail_.oldestLsn();
            target_lsn = oldest +
                         static_cast<Lsn>(options_.flush_batch_bytes) - 1;
        }

        ActiveItemList::Batch batch = ail_.takeUpToLsn(target_lsn);
        if (batch.empty()) {
            // Spurious wake-up or stale target: wait for a real state change
            // instead of busy-looping or sleeping past the next notification.
            flush_cv_.wait_for(lock, std::chrono::milliseconds(2));
            continue;
        }

        // Snapshot the latest payload of each affected object while locked.
        std::vector<std::pair<ObjectId, std::vector<std::uint8_t>>> work;
        work.reserve(batch.objects.size());
        for (ObjectId object_id : batch.objects) {
            auto payload_it = latest_payload_.find(object_id);
            if (payload_it != latest_payload_.end()) {
                work.emplace_back(object_id, payload_it->second);
            } else {
                work.emplace_back(object_id, std::vector<std::uint8_t>{});
            }
        }

        lock.unlock();
        bool all_ok = true;
        for (const auto& job : work) {
            if (sink_ && !sink_(job.first, job.second)) {
                all_ok = false;
                break;
            }
        }

        lock.lock();
        if (!all_ok) {
            ail_.reinsert(batch.entries);
            ++writeback_failures_;
            continue;
        }

        for (const auto& job : work) {
            if (!ail_.contains(job.first)) {
                latest_payload_.erase(job.first);
            }
        }
        writebacks_ += static_cast<std::uint64_t>(work.size());

        // Reclaim only the log prefix below the new oldest AIL LSN: the tail
        // must never jump past any modification still awaiting writeback.
        const Lsn new_oldest = ail_.oldestLsn();
        reclaimLocked(new_oldest == kInvalidLsn ? kMaxLsn : new_oldest - 1);
        flush_cv_.notify_all();
        push_cv_.notify_all();
    }
}

Lsn LogManager::flushObject(ObjectId object_id) {
    std::vector<std::uint8_t> payload;
    Lsn oldest;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (!ail_.contains(object_id)) {
            return kInvalidLsn;
        }
        oldest = ail_.oldestLsnFor(object_id);
        payload = latest_payload_[object_id];
    }

    if (sink_ && !sink_(object_id, payload)) {
        std::lock_guard<std::mutex> guard(mutex_);
        ++writeback_failures_;
        return kInvalidLsn;
    }

    {
        std::lock_guard<std::mutex> guard(mutex_);
        const Lsn removed = ail_.removeOldest(object_id);
        if (removed != oldest || removed == kInvalidLsn) {
            return kInvalidLsn;
        }
        ++writebacks_;
        if (!ail_.contains(object_id)) {
            latest_payload_.erase(object_id);
        }
        const Lsn new_oldest = ail_.oldestLsn();
        reclaimLocked(new_oldest == kInvalidLsn ? kMaxLsn : new_oldest - 1);
        flush_cv_.notify_all();
        return removed;
    }
}

Lsn LogManager::flushOldest() {
    ObjectId object_id = 0;
    Lsn oldest = kInvalidLsn;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (!ail_.oldestEntry(oldest, object_id)) {
            return kInvalidLsn;
        }
    }
    const Lsn removed = flushObject(object_id);
    return removed == kInvalidLsn ? kInvalidLsn : oldest;
}

void LogManager::publishCheckpoint(
    const std::shared_ptr<CilContext>& context, Lsn commit_lsn) {
    std::vector<ObjectId> object_ids;
    object_ids.reserve(context->items.size());
    for (const auto& entry : context->items) {
        object_ids.push_back(entry.first);
    }

    std::lock_guard<std::mutex> guard(mutex_);
    context->commit_lsn = commit_lsn;
    // Insertion never disturbs the objects' pre-existing older LSN slots.
    ail_.insert(commit_lsn, object_ids);
    last_commit_lsn_ = commit_lsn;
    pending_push_bytes_ = 0;
    ++checkpoints_pushed_;
    context->published = true;
    push_cv_.notify_all();
    flush_cv_.notify_all();
}

void LogManager::reclaimLocked(Lsn target_lsn) {
    const Lsn reclaimed = ring_.reclaim(target_lsn);
    if (reclaimed == kInvalidLsn) {
        tail_lsn_ = last_commit_lsn_;
    } else {
        tail_lsn_ = reclaimed - 1;
    }
}

std::size_t LogManager::reservedBytesLocked() const {
    return cil_.liveContext()->total_reserved_bytes;
}

Lsn LogManager::tailLsn() {
    std::lock_guard<std::mutex> guard(mutex_);
    return tail_lsn_;
}

Lsn LogManager::lastCommitLsn() {
    std::lock_guard<std::mutex> guard(mutex_);
    return last_commit_lsn_;
}

Stats LogManager::stats() {
    std::lock_guard<std::mutex> guard(mutex_);
    Stats snapshot;
    snapshot.total_commits = total_commits_;
    snapshot.total_merges = total_merges_;
    snapshot.checkpoints_pushed = checkpoints_pushed_;
    snapshot.writebacks = writebacks_;
    snapshot.writeback_failures = writeback_failures_;
    snapshot.full_wait_events = full_wait_events_;
    snapshot.cil_reserved_bytes = reservedBytesLocked();
    snapshot.ring_used_bytes = ring_.usedBytes();
    snapshot.ail_entry_count = ail_.size();
    snapshot.ail_object_count = ail_.objectCount();
    snapshot.queued_contexts = push_queue_.size();
    snapshot.tail_lsn = tail_lsn_;
    snapshot.last_commit_lsn = last_commit_lsn_;
    return snapshot;
}

}  // namespace xlog
