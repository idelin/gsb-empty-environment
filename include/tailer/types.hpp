#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace tailer {

using ByteOffset = std::uint64_t;
using BatchId = std::uint64_t;
using EventSeq = std::uint64_t;

/// Number of leading file bytes used to fingerprint a file generation.
constexpr std::size_t kFingerprintHeadBytes = 256;

/// 128-bit content fingerprint (two independent FNV-1a 64 hashes).
/// The fingerprint is the identity of a (inode, content-generation) pair
/// used by the ack-based checkpoint key.
struct Fingerprint {
    std::uint64_t h1 = 0;
    std::uint64_t h2 = 0;

    bool operator==(const Fingerprint& other) const {
        return h1 == other.h1 && h2 == other.h2;
    }
    bool operator!=(const Fingerprint& other) const {
        return !(*this == other);
    }

    bool empty() const { return h1 == 0 && h2 == 0; }

    std::string toHex() const;
    static Fingerprint fromHex(const std::string& hex);
};

/// Persistent checkpoint identity: a file inode plus the fingerprint of its
/// head. CopyTruncate in place rewrites the head and therefore produces a new
/// key even though the inode stays the same.
struct CheckpointKey {
    std::uint64_t inode = 0;
    Fingerprint fp{};

    bool operator==(const CheckpointKey& other) const {
        return inode == other.inode && fp == other.fp;
    }
    bool operator!=(const CheckpointKey& other) const {
        return !(*this == other);
    }

    /// Lexicographic ordering so keys can live in std::map.
    bool operator<(const CheckpointKey& other) const {
        if (inode != other.inode) return inode < other.inode;
        if (fp.h1 != other.fp.h1) return fp.h1 < other.fp.h1;
        return fp.h2 < other.fp.h2;
    }

    std::string toString() const;
};

/// One merged log event (possibly several physical lines, e.g. a stack trace).
struct LogEvent {
    EventSeq seq = 0;
    CheckpointKey source{};
    ByteOffset startOffset = 0;  ///< absolute offset of the first line byte
    ByteOffset endOffset = 0;    ///< exclusive offset after the last newline
    std::uint32_t lineCount = 0;
    bool truncated = false;      ///< hit maxEventBytes hard cap
    std::string text;            ///< lines joined with '\n', no trailing '\n'
};

/// Acknowledgement unit. All events of a batch must be consumed before the
/// checkpoint for the batch's key may advance past batch.endOffset.
struct Batch {
    BatchId id = 0;
    CheckpointKey source{};
    ByteOffset endOffset = 0;
    std::vector<LogEvent> events;
};

/// Rules for the streaming multi-line merger.
struct ParserConfig {
    /// Returns true when a complete physical line is the first line of a
    /// new event. When unset, a built-in timestamp prefix matcher is used.
    std::function<bool(const std::string& line)> isFirstLine;

    /// Lines starting with space/tab are continuation lines (indent rule).
    bool indentContinuation = true;

    /// Non-indented continuation markers, e.g. "Caused by:", "Suppressed:".
    std::vector<std::string> continuationPrefixes;

    /// Hard cap on the byte size of one merged event text. Events larger than
    /// this are force-boundary-split (and a single oversized line is cut).
    std::size_t maxEventBytes = 256u * 1024;

    /// Maximum time a completed trailing event / unterminated line may stay
    /// pending before being force-flushed, in milliseconds.
    std::uint64_t flushTimeoutMs = 5000;
};

/// Configuration for a single watched log file.
struct TailerConfig {
    std::string path;
    std::string stateDir;  ///< checkpoint file + disk ring spool directory

    std::size_t readChunkBytes = 64u * 1024;
    std::size_t memoryRingCapacity = 64;  ///< batches in the memory ring
    std::size_t batchMaxEvents = 64;      ///< max events per submitted batch
    std::size_t batchMaxBytes = 64u * 1024;

    /// Simulated/real disk ring geometry (fixed slots).
    /// Slot payload must hold at least one max-sized event batch; defaults are
    /// coherent with ParserConfig::maxEventBytes.
    std::size_t diskSlotCount = 32;
    std::size_t diskSlotBytes = 512u * 1024;

    ParserConfig parser;
};

/// Observation returned by one poll cycle, useful for tests and metrics.
struct PollResult {
    bool filePresent = false;
    bool rotated = false;          ///< rename/create with a new inode
    bool truncated = false;        ///< CopyTruncate size-shrink signal
    bool fingerprintReset = false;  ///< head fingerprint changed
    bool backpressure = false;      ///< output tiers full, reading paused
    bool timedFlush = false;        ///< flush_timeout fired
    std::size_t bytesRead = 0;
    std::size_t eventsEmitted = 0;
    std::size_t batchesEnqueued = 0;
};

/// Injectable clock so timeout behaviour is deterministic in tests.
class TimeSource {
public:
    virtual ~TimeSource() = default;
    virtual std::uint64_t nowMs() const = 0;
};

/// Monotonic steady clock used by production code.
class SteadyTimeSource final : public TimeSource {
public:
    std::uint64_t nowMs() const override;
};

/// Manual clock for deterministic unit tests.
class ManualTimeSource final : public TimeSource {
public:
    explicit ManualTimeSource(std::uint64_t startMs = 0) : now_(startMs) {}

    void advance(std::uint64_t deltaMs) { now_ += deltaMs; }
    void set(std::uint64_t ms) { now_ = ms; }
    std::uint64_t nowMs() const override { return now_; }

private:
    std::uint64_t now_;
};

}  // namespace tailer
