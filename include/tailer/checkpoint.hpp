#pragma once

#include "tailer/types.hpp"
#include "tailer/file_util.hpp"

#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace tailer {

/// Persistent (inode, fingerprint) -> committed byte offset store.
/// The file is a small line-oriented format rewritten atomically on every
/// advance, so a crash never leaves a torn checkpoint.
class CheckpointStore {
public:
    explicit CheckpointStore(std::string filePath) : path_(std::move(filePath)) {
        load();
    }

    const std::string& path() const { return path_; }

    bool load() {
        std::ifstream in(path_);
        if (!in.good()) return false;
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream iss(line);
            std::string tag;
            std::uint64_t inode = 0;
            std::uint64_t offset = 0;
            std::string h1Hex;
            std::string h2Hex;
            if (! (iss >> tag >> inode >> h1Hex >> h2Hex >> offset)) continue;
            if (tag != "CKP1") continue;
            Fingerprint fp = Fingerprint::fromHex(h1Hex + h2Hex);
            if (fp.empty()) continue;
            commits_[CheckpointKey{inode, fp}] = offset;
        }
        return true;
    }

    /// Persist one key's committed offset (atomic replace + fsync).
    bool save(const CheckpointKey& key, ByteOffset offset) {
        commits_[key] = offset;
        std::string content = "TAILER-CHECKPOINT-V1\n";
        for (const auto& entry : commits_) {
            content += "CKP1 ";
            content += std::to_string(entry.first.inode);
            content.push_back(' ');
            content += entry.first.fp.toHex().substr(0, 16);
            content.push_back(' ');
            content += entry.first.fp.toHex().substr(16, 16);
            content.push_back(' ');
            content += std::to_string(entry.second);
            content.push_back('\n');
        }
        writeFileAtomic(path_, content);
        return true;
    }

    std::optional<ByteOffset> get(const CheckpointKey& key) const {
        auto it = commits_.find(key);
        if (it == commits_.end()) return std::nullopt;
        return it->second;
    }

    ByteOffset getOrZero(const CheckpointKey& key) const {
        return get(key).value_or(0);
    }

    const std::map<CheckpointKey, ByteOffset>& all() const { return commits_; }

private:
    std::string path_;
    std::map<CheckpointKey, ByteOffset> commits_;
};

/// Tracks pending batches and merges out-of-order acknowledgements.
///
/// For each (inode, fingerprint) key, batches are registered in offset order.
/// A checkpoint advances only over the longest prefix whose batches are all
/// acknowledged; already-acked later batches are merged the moment the gap
/// closes. Every advance is immediately persisted through CheckpointStore.
class AckManager {
public:
    explicit AckManager(CheckpointStore& store) : store_(store) {}

    /// Register a pending batch. @p eventSeqs may be empty for batch-level ack.
    BatchId registerBatch(const CheckpointKey& key, ByteOffset endOffset,
                          std::vector<EventSeq> eventSeqs = {}) {
        BatchId id = nextBatchId_++;
        BatchState state;
        state.id = id;
        state.key = key;
        state.endOffset = endOffset;
        state.seqs = std::move(eventSeqs);
        state.ackedEvents.assign(state.seqs.size(), false);
        state.order = nextOrder_++;
        batches_.emplace(id, state);
        for (EventSeq seq : batches_.at(id).seqs) {
            eventToBatch_[seq] = id;
        }
        KeyState& ks = keyStates_[key];
        ks.byOrder.emplace(state.order, id);
        if (!ks.committedInitialized) {
            ks.committed = store_.getOrZero(key);
            ks.committedInitialized = true;
        }
        return id;
    }

    /// Acknowledge an entire batch (all its events consumed).
    void ackBatch(BatchId id) {
        auto it = batches_.find(id);
        if (it == batches_.end()) return;
        it->second.batchAcked = true;
        for (std::size_t i = 0; i < it->second.ackedEvents.size(); ++i) {
            it->second.ackedEvents[i] = true;
        }
        // Copy the key: advanceContiguous erases the batch node that owns the
        // key, so passing a reference would dangle.
        advanceContiguous(it->second.key);
    }

    /// Acknowledge a single event. A batch becomes acked once every event in
    /// it has been acknowledged. Returns true if this completed a batch.
    bool ackEvent(EventSeq seq) {
        auto it = eventToBatch_.find(seq);
        if (it == eventToBatch_.end()) return false;
        BatchState& batch = batches_.at(it->second);
        for (std::size_t i = 0; i < batch.seqs.size(); ++i) {
            if (batch.seqs[i] == seq) batch.ackedEvents[i] = true;
        }
        bool all = batch.batchAcked;
        if (!all) {
            all = true;
            for (bool acked : batch.ackedEvents) {
                if (!acked) { all = false; break; }
            }
        if (all) batch.batchAcked = true;
        }
        if (all) advanceContiguous(batch.key);  // key copied by value
        return all;
    }

    /// Latest persisted/contiguous committed offset for a key.
    ByteOffset committedOffset(const CheckpointKey& key) const {
        auto it = keyStates_.find(key);
        if (it == keyStates_.end() || !it->second.committedInitialized) {
            return store_.getOrZero(key);
        }
        return it->second.committed;
    }

    std::size_t pendingBatchCount() const { return batches_.size(); }

    std::size_t pendingEventCount() const {
        std::size_t total = 0;
        for (const auto& entry : batches_) total += entry.second.seqs.size();
        return total;
    }

private:
    struct BatchState {
        BatchId id = 0;
        CheckpointKey key{};
        ByteOffset endOffset = 0;
        std::uint64_t order = 0;
        std::vector<EventSeq> seqs;
        std::vector<bool> ackedEvents;
        bool batchAcked = false;
    };

    struct KeyState {
        std::map<std::uint64_t, BatchId> byOrder;
        ByteOffset committed = 0;
        bool committedInitialized = false;
    };

    void advanceContiguous(CheckpointKey key) {
        KeyState& ks = keyStates_[key];
        if (!ks.committedInitialized) {
            ks.committed = store_.getOrZero(key);
            ks.committedInitialized = true;
        }
        while (!ks.byOrder.empty()) {
            auto orderIt = ks.byOrder.begin();
            BatchId batchId = orderIt->second;
            auto batchIt = batches_.find(batchId);
            if (batchIt == batches_.end()) {
                ks.byOrder.erase(orderIt);
                continue;
            }
            BatchState& batch = batchIt->second;
            if (!batch.batchAcked) break;
            for (EventSeq seq : batch.seqs) eventToBatch_.erase(seq);
            ByteOffset endOffset = batch.endOffset;
            batches_.erase(batchIt);
            ks.byOrder.erase(orderIt);
            ks.committed = endOffset;
            store_.save(key, ks.committed);
        }
    }

    CheckpointStore& store_;
    BatchId nextBatchId_ = 1;
    std::uint64_t nextOrder_ = 0;
    std::map<BatchId, BatchState> batches_;
    std::map<EventSeq, BatchId> eventToBatch_;
    std::map<CheckpointKey, KeyState> keyStates_;
};

}  // namespace tailer
