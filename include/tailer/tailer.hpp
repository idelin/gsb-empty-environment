#pragma once

#include "tailer/checkpoint.hpp"
#include "tailer/disk_ring.hpp"
#include "tailer/file_util.hpp"
#include "tailer/line_parser.hpp"
#include "tailer/output_ring.hpp"
#include "tailer/types.hpp"

#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace tailer {

inline SteadyTimeSource& defaultTimeSource() {
    static SteadyTimeSource instance;
    return instance;
}

/// Pure generation-detection result. Kept as a free function so the rotation /
/// CopyTruncate decision table is unit-testable without a filesystem.
enum class GenAction {
    Absent,       ///< path does not exist
    Initialize,   ///< no tracked generation yet
    Continue,     ///< same inode, size and head fingerprint stable
    Rotate,       ///< inode changed: rename/create rotation
    Truncate      ///< same inode but size shrank and/or head fingerprint changed
};

struct TrackedGeneration {
    bool active = false;
    std::uint64_t inode = 0;
    Fingerprint fingerprint{};
    ByteOffset readOffset = 0;
    /// Raw head bytes captured when the generation was first observed
    /// (up to 256). Used for prefix-stable truncation detection.
    std::string headSample;
};

struct FileObservation {
    bool exists = false;
    std::uint64_t inode = 0;
    std::uint64_t size = 0;
    Fingerprint fingerprint{};
    /// Current raw leading head bytes (up to 256).
    std::string headBytes;
};

inline GenAction decideGeneration(const TrackedGeneration& tracked,
                                  const FileObservation& observed) {
    if (!observed.exists) return GenAction::Absent;
    if (!tracked.active) return GenAction::Initialize;
    if (observed.inode != tracked.inode) return GenAction::Rotate;
    // CopyTruncate signal 1: current size fell below the offset we have read.
    if (observed.size < tracked.readOffset) return GenAction::Truncate;
    // CopyTruncate signal 2: the head content changed. The captured head sample
    // must remain a prefix of the current head. This prefix rule is stable for
    // append growth even when a file initially shorter than 256 bytes grows
    // past the fingerprint window (the hash alone would extend and mismatch).
    if (!tracked.headSample.empty()) {
        const std::string& sample = tracked.headSample;
        bool headIntact =
            observed.headBytes.size() >= sample.size() &&
            observed.headBytes.compare(0, sample.size(), sample) == 0;
        if (!headIntact) return GenAction::Truncate;
    } else if (observed.fingerprint != tracked.fingerprint) {
        // Fallback for callers that only carry hashes.
        return GenAction::Truncate;
    }
    return GenAction::Continue;
}

/// High-level file tailing engine.
///
/// One instance watches one path. Drive it by calling poll() in a loop, fetch
/// batches with fetchBatch(), and acknowledge them with ackBatch()/ackEvent().
/// Checkpoints advance only over contiguous fully-acked batches per
/// (inode, fingerprint) and are persisted immediately, so a new Tailer over the
/// same stateDir resumes exactly at the last contiguous acknowledged offset.
class Tailer {
public:
    /// @param diskStore optional simulated disk (tests); when null a real
    ///        file-backed ring is created under config.stateDir.
    Tailer(TailerConfig config, TimeSource& clock = defaultTimeSource(),
           std::shared_ptr<IDiskStore> diskStore = nullptr);

    ~Tailer();

    Tailer(const Tailer&) = delete;
    Tailer& operator=(const Tailer&) = delete;

    /// One non-blocking scan+read+parse+enqueue cycle.
    PollResult poll();

    /// Force-flush the parser's trailing pending event (EOF / test barrier).
    PollResult flushPending();

    /// Pop the next delivered batch (memory tier first, then disk tier).
    bool fetchBatch(Batch& out);

    /// Acknowledge a whole batch; may advance and persist checkpoints.
    void ackBatch(BatchId id);

    /// Acknowledge one event; completes its batch once all events are acked.
    bool ackEvent(EventSeq seq);

    AckManager& ackManager() { return ackManager_; }
    CheckpointStore& checkpointStore() { return *checkpointStore_; }
    const TailerConfig& config() const { return config_; }

    bool hasActiveGeneration() const { return generation_.active; }
    CheckpointKey currentKey() const { return generation_.key; }
    ByteOffset currentReadOffset() const { return generation_.readOffset; }
    std::size_t outboxSize() const { return outbox_.size(); }
    TieredOutputRing& outputRing() { return output_; }
    LineParser& parser() { return parser_; }

private:
    struct GenerationState {
        bool active = false;
        std::uint64_t inode = 0;
        Fingerprint fp{};
        CheckpointKey key{};
        ByteOffset readOffset = 0;
        std::string headSample;
    };

    void pumpOutbox(PollResult& result);
    void initializeGeneration(const FileInfo& info);
    void handleRotation(const FileInfo& newInfo, std::uint64_t nowMs,
                        PollResult& result);
    void handleTruncation(std::uint64_t nowMs, PollResult& result);
    void readAvailable(std::uint64_t nowMs, PollResult& result);
    void submitParsed(std::vector<ParsedEvent>& events,
                      const CheckpointKey& key, PollResult& result);
    void closeGeneration();

    TailerConfig config_;
    TimeSource& clock_;
    std::unique_ptr<CheckpointStore> checkpointStore_;
    AckManager ackManager_;
    TieredOutputRing output_;
    LineParser parser_;
    PosixFile file_;
    GenerationState generation_;
    std::deque<Batch> outbox_;
    EventSeq nextSeq_ = 1;
};

}  // namespace tailer
