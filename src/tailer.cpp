#define _GNU_SOURCE 1

#include "tailer/tailer.hpp"

#include <chrono>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tailer {

std::uint64_t SteadyTimeSource::nowMs() const {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

namespace {

std::shared_ptr<IDiskStore> makeDiskStore(const TailerConfig& config,
                                          std::shared_ptr<IDiskStore> injected) {
    ensureDirectory(config.stateDir);
    if (injected) return injected;
    const std::uint64_t ringBytes =
        detail::kDiskRingHeaderBytes +
        static_cast<std::uint64_t>(config.diskSlotCount) *
            static_cast<std::uint64_t>(config.diskSlotBytes);
    return std::make_shared<FileDiskStore>(config.stateDir + "/spool-ring.dat",
                                          ringBytes);
}

}  // namespace

Tailer::Tailer(TailerConfig config, TimeSource& clock,
               std::shared_ptr<IDiskStore> diskStore)
    : config_(std::move(config)),
      clock_(clock),
      checkpointStore_(
          std::make_unique<CheckpointStore>(config_.stateDir + "/checkpoints.dat")),
      ackManager_(*checkpointStore_),
      output_(config_.memoryRingCapacity,
              makeDiskStore(config_, std::move(diskStore)),
              config_.diskSlotCount, config_.diskSlotBytes),
      parser_(config_.parser) {
    if (config_.path.empty()) {
        throw std::invalid_argument("TailerConfig.path must not be empty");
    }
    if (config_.readChunkBytes == 0U) config_.readChunkBytes = 64U * 1024U;
    if (config_.memoryRingCapacity == 0U) config_.memoryRingCapacity = 1U;
    if (config_.batchMaxEvents == 0U) config_.batchMaxEvents = 1U;
    ensureDirectory(config_.stateDir);
}

Tailer::~Tailer() = default;

void Tailer::closeGeneration() {
    file_.close();
    generation_ = GenerationState{};
    parser_.reset();
}

void Tailer::initializeGeneration(const FileInfo& info) {
    file_.open(config_.path);
    std::string headSample = file_.readHeadSample(kFingerprintHeadBytes);
    Fingerprint fp = fingerprintBytes(headSample.data(), headSample.size());
    CheckpointKey key{info.inode, fp};
    ByteOffset resume = ackManager_.committedOffset(key);

    generation_.active = true;
    generation_.inode = info.inode;
    generation_.fp = fp;
    generation_.key = key;
    generation_.readOffset = resume;
    generation_.headSample = std::move(headSample);
    parser_.reset();
}

void Tailer::pumpOutbox(PollResult& result) {
    while (!outbox_.empty()) {
        if (!output_.push(outbox_.front())) {
            result.backpressure = true;
            return;
        }
        outbox_.pop_front();
        ++result.batchesEnqueued;
    }
}

void Tailer::submitParsed(std::vector<ParsedEvent>& events,
                          const CheckpointKey& key, PollResult& result) {
    std::vector<LogEvent> converted;
    converted.reserve(events.size());
    for (ParsedEvent& parsed : events) {
        LogEvent event;
        event.seq = nextSeq_++;
        event.source = key;
        event.startOffset = parsed.startOffset;
        event.endOffset = parsed.endOffset;
        event.lineCount = parsed.lineCount;
        event.truncated = parsed.truncated;
        event.text = std::move(parsed.text);
        converted.push_back(std::move(event));
    }

    std::vector<LogEvent> chunk;
    std::size_t chunkBytes = 0;
    auto flushChunk = [&]() {
        if (chunk.empty()) return;
        Batch batch;
        batch.source = key;
        batch.events = std::move(chunk);
        batch.endOffset = batch.events.back().endOffset;
        std::vector<EventSeq> seqs;
        seqs.reserve(batch.events.size());
        for (const LogEvent& event : batch.events) seqs.push_back(event.seq);
        batch.id = ackManager_.registerBatch(key, batch.endOffset, std::move(seqs));
        outbox_.push_back(std::move(batch));
        chunk.clear();
        chunkBytes = 0;
    };

    for (LogEvent& event : converted) {
        std::size_t eventBytes = event.text.size();
        if (!chunk.empty() &&
            (chunk.size() >= config_.batchMaxEvents ||
             chunkBytes + eventBytes > config_.batchMaxBytes)) {
            flushChunk();
        }
        chunk.push_back(std::move(event));
        chunkBytes += eventBytes;
        if (chunk.size() >= config_.batchMaxEvents ||
            chunkBytes >= config_.batchMaxBytes) {
            flushChunk();
        }
    }
    flushChunk();
    (void)result;
}

void Tailer::readAvailable(std::uint64_t nowMs, PollResult& result) {
    std::vector<char> buffer(config_.readChunkBytes);
    std::vector<ParsedEvent> emitted;
    while (generation_.active && file_.valid()) {
        std::size_t read = file_.readAt(buffer.data(), buffer.size(),
                                        generation_.readOffset);
        if (read == 0U) break;
        result.bytesRead += read;
        std::vector<ParsedEvent> events =
            parser_.feed(buffer.data(), read, generation_.readOffset, nowMs);
        emitted.insert(emitted.end(),
                       std::make_move_iterator(events.begin()),
                       std::make_move_iterator(events.end()));
        generation_.readOffset += read;
        if (read < config_.readChunkBytes) break;
    }
    if (!emitted.empty()) {
        result.eventsEmitted += emitted.size();
        submitParsed(emitted, generation_.key, result);
    }
}

void Tailer::handleRotation(const FileInfo& newInfo, std::uint64_t nowMs,
                            PollResult& result) {
    // Critical ordering step: finish reading the OLD handle (the renamed
    // inode stays reachable through our open fd) all the way to EOF and merge
    // its trailing lines before touching the new file.
    readAvailable(nowMs, result);
    std::vector<ParsedEvent> oldTail = parser_.flush(nowMs);
    if (!oldTail.empty()) {
        result.eventsEmitted += oldTail.size();
        submitParsed(oldTail, generation_.key, result);
    }
    pumpOutbox(result);

    file_.close();
    parser_.reset();
    initializeGeneration(newInfo);
}

void Tailer::handleTruncation(std::uint64_t nowMs, PollResult& result) {
    // Preserve bytes already read from the old content generation.
    std::vector<ParsedEvent> oldTail = parser_.flush(nowMs);
    if (!oldTail.empty()) {
        result.eventsEmitted += oldTail.size();
        submitParsed(oldTail, generation_.key, result);
    }
    pumpOutbox(result);

    // CopyTruncate: same inode and open fd; the new head sample/fingerprint
    // identifies the rewritten generation and reading restarts at offset zero.
    std::string newHead = file_.readHeadSample(kFingerprintHeadBytes);
    Fingerprint newFingerprint =
        fingerprintBytes(newHead.data(), newHead.size());
    generation_.fp = newFingerprint;
    generation_.headSample = std::move(newHead);
    generation_.key = CheckpointKey{generation_.inode, newFingerprint};
    generation_.readOffset = 0;
    parser_.reset();
}

PollResult Tailer::poll() {
    PollResult result;
    pumpOutbox(result);
    if (!outbox_.empty()) {
        result.backpressure = true;
        return result;
    }

    const std::uint64_t nowMs = clock_.nowMs();
    FileInfo info;
    const bool exists = statFile(config_.path, info);
    result.filePresent = exists;

    if (!exists) {
        if (generation_.active) {
            readAvailable(nowMs, result);
            std::vector<ParsedEvent> tail = parser_.flush(nowMs);
            if (!tail.empty()) {
                result.eventsEmitted += tail.size();
                submitParsed(tail, generation_.key, result);
            }
            pumpOutbox(result);
            closeGeneration();
        }
        return result;
    }

    if (!generation_.active) {
        initializeGeneration(info);
    } else {
        std::string currentHead =
            file_.valid() ? file_.readHeadSample(kFingerprintHeadBytes)
                          : std::string{};
        Fingerprint currentFp =
            fingerprintBytes(currentHead.data(), currentHead.size());
        TrackedGeneration tracked{true, generation_.inode, generation_.fp,
                                  generation_.readOffset,
                                  generation_.headSample};
        FileObservation observed{true, info.inode, info.size, currentFp,
                                  currentHead};
        GenAction action = decideGeneration(tracked, observed);

        if (action == GenAction::Rotate) {
            result.rotated = true;
            handleRotation(info, nowMs, result);
        } else if (action == GenAction::Truncate) {
            result.truncated = info.size < generation_.readOffset;
            result.fingerprintReset = true;
            handleTruncation(nowMs, result);
        }
    }

    if (generation_.active) {
        readAvailable(nowMs, result);
        std::vector<ParsedEvent> timed = parser_.tick(nowMs);
        if (!timed.empty()) {
            result.timedFlush = true;
            result.eventsEmitted += timed.size();
            submitParsed(timed, generation_.key, result);
        }
        pumpOutbox(result);
    }
    return result;
}

PollResult Tailer::flushPending() {
    PollResult result;
    pumpOutbox(result);
    if (generation_.active) {
        const std::uint64_t nowMs = clock_.nowMs();
        std::vector<ParsedEvent> tail = parser_.flush(nowMs);
        if (!tail.empty()) {
            result.eventsEmitted += tail.size();
            submitParsed(tail, generation_.key, result);
        }
        pumpOutbox(result);
    }
    return result;
}

bool Tailer::fetchBatch(Batch& out) { return output_.pop(out); }

void Tailer::ackBatch(BatchId id) { ackManager_.ackBatch(id); }

bool Tailer::ackEvent(EventSeq seq) { return ackManager_.ackEvent(seq); }

}  // namespace tailer
