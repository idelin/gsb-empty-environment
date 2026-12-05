#include "cbt/cbt_engine.hpp"
#include "cbt/persistence_format.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <string>
#include <utility>

namespace cbt {
namespace {

class PayloadWriter {
public:
    void writeU32(uint32_t value) {
        uint8_t bytes[sizeof(uint32_t)] = {};
        persistence::writeLittleEndian32(bytes, value);
        data_.insert(data_.end(), bytes, bytes + sizeof(bytes));
    }

    void writeU64(uint64_t value) {
        uint8_t bytes[sizeof(uint64_t)] = {};
        persistence::writeLittleEndian64(bytes, value);
        data_.insert(data_.end(), bytes, bytes + sizeof(bytes));
    }

    void writeBytes(const std::vector<uint8_t>& bytes) {
        writeU64(static_cast<uint64_t>(bytes.size()));
        data_.insert(data_.end(), bytes.begin(), bytes.end());
    }

    const std::vector<uint8_t>& data() const noexcept {
        return data_;
    }

private:
    std::vector<uint8_t> data_;
};

class PayloadReader {
public:
    explicit PayloadReader(const std::vector<uint8_t>& data) : data_(data) {}

    uint32_t readU32() {
        ensure(sizeof(uint32_t));
        const uint32_t value = persistence::readLittleEndian32(data_.data() + position_);
        position_ += sizeof(uint32_t);
        return value;
    }

    uint64_t readU64() {
        ensure(sizeof(uint64_t));
        const uint64_t value = persistence::readLittleEndian64(data_.data() + position_);
        position_ += sizeof(uint64_t);
        return value;
    }

    std::vector<uint8_t> readBytes() {
        const uint64_t length = readU64();
        if (length > data_.size() - position_) {
            throw CbtPersistenceError("truncated payload byte blob");
        }
        std::vector<uint8_t> bytes(
            data_.begin() + static_cast<std::ptrdiff_t>(position_),
            data_.begin() + static_cast<std::ptrdiff_t>(position_ + length));
        position_ += static_cast<std::size_t>(length);
        return bytes;
    }

    bool atEnd() const noexcept {
        return position_ == data_.size();
    }

private:
    void ensure(std::size_t size) const {
        if (position_ + size > data_.size()) {
            throw CbtPersistenceError("truncated engine payload");
        }
    }

    const std::vector<uint8_t>& data_;
    std::size_t position_ = 0;
};

std::array<uint8_t, persistence::kHeaderSize> makeHeader(
    uint32_t flags,
    uint64_t volume_size,
    uint32_t block_size,
    uint64_t snapshot_count,
    uint64_t payload_size,
    uint64_t payload_checksum) {
    std::array<uint8_t, persistence::kHeaderSize> header{};
    std::copy_n(persistence::kMagic, 8, header.begin() + persistence::kMagicOffset);
    persistence::writeLittleEndian32(header.data() + persistence::kVersionOffset,
                                     persistence::kVersion);
    persistence::writeLittleEndian32(header.data() + persistence::kHeaderSizeOffset,
                                     persistence::kHeaderSize);
    persistence::writeLittleEndian32(header.data() + persistence::kFlagsOffset, flags);
    persistence::writeLittleEndian32(header.data() + persistence::kReservedOffset, 0);
    persistence::writeLittleEndian64(header.data() + persistence::kVolumeSizeOffset,
                                     volume_size);
    persistence::writeLittleEndian32(header.data() + persistence::kBlockSizeOffset,
                                     block_size);
    persistence::writeLittleEndian32(header.data() + persistence::kReserved2Offset, 0);
    persistence::writeLittleEndian64(header.data() + persistence::kSnapshotCountOffset,
                                     snapshot_count);
    persistence::writeLittleEndian64(header.data() + persistence::kPayloadOffsetOffset,
                                     persistence::kHeaderSize);
    persistence::writeLittleEndian64(header.data() + persistence::kPayloadSizeOffset,
                                     payload_size);
    persistence::writeLittleEndian64(header.data() + persistence::kPayloadCrcOffset,
                                     payload_checksum);

    const uint64_t header_checksum =
        persistence::fnv1a64(header.data(), persistence::kHeaderCrcOffset);
    persistence::writeLittleEndian64(header.data() + persistence::kHeaderCrcOffset,
                                     header_checksum);
    return header;
}

void writeStreamBytes(std::ofstream& stream, const uint8_t* data, std::size_t size) {
    stream.write(reinterpret_cast<const char*>(data),
                 static_cast<std::streamsize>(size));
    if (!stream) {
        throw CbtPersistenceError("failed to write CBT persistence file");
    }
}

} // namespace

CbtEngine::CbtEngine(uint64_t volume_size, uint32_t block_size)
    : volume_size_(volume_size),
      block_size_(block_size),
      active_bitmap_(std::make_unique<DirtyBitmap>(volume_size, block_size)) {}

CbtEngine::~CbtEngine() = default;

uint64_t CbtEngine::volumeSize() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return volume_size_;
}

uint32_t CbtEngine::blockSize() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return block_size_;
}

EngineStatus CbtEngine::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    EngineStatus result;
    result.volume_size = volume_size_;
    result.block_size = block_size_;
    result.snapshot_count = static_cast<uint64_t>(snapshots_.size());
    result.latest_snapshot_id = snapshots_.empty() ? 0ULL : snapshots_.back()->id;
    result.invalidated = invalidated_;
    result.recovery_status = recovery_status_;
    return result;
}

std::vector<SnapshotInfo> CbtEngine::snapshots() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<SnapshotInfo> result;
    result.reserve(snapshots_.size());
    for (const auto& snapshot : snapshots_) {
        uint64_t dirty_blocks = 0;
        for (uint64_t block = 0; block < snapshot->bitmap->blockCount(); ++block) {
            if (snapshot->bitmap->isBlockDirty(block)) {
                ++dirty_blocks;
            }
        }
        result.push_back(SnapshotInfo{
            snapshot->id,
            snapshot->volume_size,
            dirty_blocks,
        });
    }
    return result;
}

CbtEngine::Snapshot* CbtEngine::findSnapshotLocked(uint64_t snapshot_id) {
    for (const auto& snapshot : snapshots_) {
        if (snapshot->id == snapshot_id) {
            return snapshot.get();
        }
    }
    return nullptr;
}

const CbtEngine::Snapshot* CbtEngine::findSnapshotLocked(uint64_t snapshot_id) const {
    for (const auto& snapshot : snapshots_) {
        if (snapshot->id == snapshot_id) {
            return snapshot.get();
        }
    }
    return nullptr;
}

uint64_t CbtEngine::createSnapshot() {
    std::lock_guard<std::mutex> lock(mutex_);

    auto new_active = std::make_unique<DirtyBitmap>(volume_size_, block_size_);
    auto frozen_bitmap = std::move(active_bitmap_);
    active_bitmap_ = std::move(new_active);

    auto snapshot = std::make_unique<Snapshot>();
    snapshot->id = next_snapshot_id_;
    snapshot->volume_size = volume_size_;
    snapshot->bitmap = std::move(frozen_bitmap);

    const uint64_t snapshot_id = next_snapshot_id_;
    ++next_snapshot_id_;
    snapshots_.push_back(std::move(snapshot));
    return snapshot_id;
}

bool CbtEngine::deleteSnapshot(uint64_t snapshot_id) {
    if (snapshot_id == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    auto iterator = std::find_if(snapshots_.begin(), snapshots_.end(),
                                 [snapshot_id](const std::unique_ptr<Snapshot>& item) {
                                     return item->id == snapshot_id;
                                 });
    if (iterator == snapshots_.end()) {
        return false;
    }

    auto deleted_snapshot = std::move(*iterator);
    auto successor_iterator = snapshots_.erase(iterator);

    if (successor_iterator != snapshots_.end()) {
        (*successor_iterator)->bitmap->mergeFromEarlier(*deleted_snapshot->bitmap);
    } else {
        active_bitmap_->mergeFromEarlier(*deleted_snapshot->bitmap);
    }
    return true;
}

void CbtEngine::write(uint64_t offset, uint64_t length) {
    std::lock_guard<std::mutex> lock(mutex_);
    active_bitmap_->markWrite(offset, length);
}

void CbtEngine::trim(uint64_t offset, uint64_t length) {
    std::lock_guard<std::mutex> lock(mutex_);
    active_bitmap_->markTrim(offset, length);
}

void CbtEngine::zeroRange(uint64_t offset, uint64_t length) {
    std::lock_guard<std::mutex> lock(mutex_);
    active_bitmap_->markZeroRange(offset, length);
}

void CbtEngine::resizeVolume(uint64_t new_volume_size) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (new_volume_size <= volume_size_) {
        throw CbtError("online volume resize only supports growth");
    }

    for (const auto& snapshot : snapshots_) {
        snapshot->bitmap->resizeVolume(new_volume_size);
        snapshot->volume_size = new_volume_size;
    }
    active_bitmap_->markExpansion(volume_size_, new_volume_size);
    volume_size_ = new_volume_size;
}

DiffPlan CbtEngine::fullSyncPlanLocked(const std::string& reason) const {
    DiffPlan plan;
    plan.full_sync_required = true;
    plan.reason = reason;
    plan.ranges.push_back(ChangeRange{0, volume_size_, false});
    return plan;
}

DiffPlan CbtEngine::buildDiffLocked(uint64_t from_snapshot,
                                   uint64_t to_snapshot,
                                   bool include_active) const {
    if (invalidated_) {
        return fullSyncPlanLocked("bitmap invalidated after unsafe recovery");
    }

    if (from_snapshot != 0 && findSnapshotLocked(from_snapshot) == nullptr) {
        throw CbtError("unknown from snapshot id");
    }

    if (include_active) {
        if (from_snapshot != 0 && findSnapshotLocked(from_snapshot) == nullptr) {
            throw CbtError("unknown from snapshot id");
        }
    } else {
        if (findSnapshotLocked(to_snapshot) == nullptr) {
            throw CbtError("unknown to snapshot id");
        }
        if (from_snapshot >= to_snapshot) {
            throw CbtError("snapshot diff requires from id < to id");
        }
    }

    DirtyBitmap merged(volume_size_, block_size_);
    for (const auto& snapshot : snapshots_) {
        const bool after_from = snapshot->id > from_snapshot;
        const bool before_to = include_active || snapshot->id <= to_snapshot;
        if (after_from && before_to) {
            merged.appendLater(*snapshot->bitmap);
        }
    }

    if (include_active) {
        merged.appendLater(*active_bitmap_);
    }

    return DiffPlan{merged.buildRanges(), false, std::string()};
}

DiffPlan CbtEngine::diffSnapshots(uint64_t from_snapshot, uint64_t to_snapshot) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return buildDiffLocked(from_snapshot, to_snapshot, false);
}

DiffPlan CbtEngine::diffToActive(uint64_t from_snapshot) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return buildDiffLocked(from_snapshot, 0, true);
}

DiffPlan CbtEngine::fullSyncPlan() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return fullSyncPlanLocked("full synchronization requested");
}

bool CbtEngine::isInvalidated() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return invalidated_;
}

RecoveryStatus CbtEngine::recoveryStatus() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return recovery_status_;
}

void CbtEngine::acknowledgeFullSync() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!invalidated_) {
        return;
    }
    invalidated_ = false;
    recovery_status_ = RecoveryStatus::CleanShutdown;
    snapshots_.clear();
    next_snapshot_id_ = 1;
    active_bitmap_ = std::make_unique<DirtyBitmap>(volume_size_, block_size_);
}

void CbtEngine::invalidateForRecoveryLocked(RecoveryStatus status) {
    invalidated_ = true;
    recovery_status_ = status;
    snapshots_.clear();
    next_snapshot_id_ = 1;
    active_bitmap_->markAllData();
}

bool CbtEngine::save(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);

    PayloadWriter payload_writer;
    payload_writer.writeU64(volume_size_);
    payload_writer.writeU32(block_size_);
    payload_writer.writeU64(static_cast<uint64_t>(snapshots_.size()));
    payload_writer.writeBytes(active_bitmap_->serialize());

    for (const auto& snapshot : snapshots_) {
        payload_writer.writeU64(snapshot->id);
        payload_writer.writeU64(snapshot->volume_size);
        payload_writer.writeBytes(snapshot->bitmap->serialize());
    }

    const std::vector<uint8_t>& payload = payload_writer.data();
    const uint64_t payload_checksum =
        persistence::fnv1a64(payload.data(), payload.size());
    const std::array<uint8_t, persistence::kHeaderSize> in_use_header = makeHeader(
        persistence::kFlagInUse,
        volume_size_,
        block_size_,
        static_cast<uint64_t>(snapshots_.size()),
        payload.size(),
        payload_checksum);
    const std::array<uint8_t, persistence::kHeaderSize> clean_header = makeHeader(
        0,
        volume_size_,
        block_size_,
        static_cast<uint64_t>(snapshots_.size()),
        payload.size(),
        payload_checksum);

    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        throw CbtPersistenceError("cannot open CBT persistence file: " + path);
    }

    writeStreamBytes(output, in_use_header.data(), in_use_header.size());
    writeStreamBytes(output, payload.data(), payload.size());
    output.flush();
    if (!output) {
        throw CbtPersistenceError("failed to flush CBT persistence file: " + path);
    }

    output.seekp(0, std::ios::beg);
    writeStreamBytes(output, clean_header.data(), clean_header.size());
    output.flush();
    output.close();
    if (!output) {
        throw CbtPersistenceError("failed to close CBT persistence file: " + path);
    }
    return true;
}

LoadResult CbtEngine::loadWithStatus(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw CbtPersistenceError("cannot open CBT persistence file: " + path);
    }

    std::array<uint8_t, persistence::kHeaderSize> header{};
    input.read(reinterpret_cast<char*>(header.data()),
               static_cast<std::streamsize>(header.size()));
    if (!input) {
        throw CbtPersistenceError("truncated CBT persistence header: " + path);
    }

    if (!std::equal(persistence::kMagic, persistence::kMagic + 8,
                    header.begin() + persistence::kMagicOffset)) {
        throw CbtPersistenceError("bad CBT magic: " + path);
    }

    const uint32_t version =
        persistence::readLittleEndian32(header.data() + persistence::kVersionOffset);
    const uint32_t header_size =
        persistence::readLittleEndian32(header.data() + persistence::kHeaderSizeOffset);
    const uint32_t flags =
        persistence::readLittleEndian32(header.data() + persistence::kFlagsOffset);
    const uint64_t volume_size =
        persistence::readLittleEndian64(header.data() + persistence::kVolumeSizeOffset);
    const uint32_t block_size =
        persistence::readLittleEndian32(header.data() + persistence::kBlockSizeOffset);
    const uint64_t snapshot_count =
        persistence::readLittleEndian64(header.data() + persistence::kSnapshotCountOffset);
    const uint64_t payload_offset =
        persistence::readLittleEndian64(header.data() + persistence::kPayloadOffsetOffset);
    const uint64_t payload_size =
        persistence::readLittleEndian64(header.data() + persistence::kPayloadSizeOffset);
    const uint64_t stored_payload_checksum =
        persistence::readLittleEndian64(header.data() + persistence::kPayloadCrcOffset);
    const uint64_t stored_header_checksum =
        persistence::readLittleEndian64(header.data() + persistence::kHeaderCrcOffset);

    if (version != persistence::kVersion || header_size != persistence::kHeaderSize ||
        payload_offset != persistence::kHeaderSize) {
        throw CbtPersistenceError("unsupported CBT persistence format: " + path);
    }

    auto make_invalidated_engine = [&](RecoveryStatus status,
                                       std::string detail) -> LoadResult {
        auto engine = std::make_unique<CbtEngine>(volume_size, block_size);
        engine->invalidateForRecoveryLocked(status);
        return LoadResult{std::move(engine), status, std::move(detail)};
    };

    if ((flags & persistence::kFlagInUse) != 0U) {
        return make_invalidated_engine(
            RecoveryStatus::UnsafeInUseInvalidated,
            "IN_USE marker remained set; bitmap is not trusted");
    }

    const uint64_t actual_header_checksum =
        persistence::fnv1a64(header.data(), persistence::kHeaderCrcOffset);
    if (actual_header_checksum != stored_header_checksum) {
        return make_invalidated_engine(
            RecoveryStatus::ChecksumInvalidated,
            "header checksum mismatch; forcing full resynchronization");
    }

    input.seekg(static_cast<std::streamoff>(payload_offset), std::ios::beg);
    if (!input) {
        throw CbtPersistenceError("cannot seek CBT payload: " + path);
    }

    std::vector<uint8_t> payload(static_cast<std::size_t>(payload_size));
    input.read(reinterpret_cast<char*>(payload.data()),
               static_cast<std::streamsize>(payload.size()));
    if (!input) {
        throw CbtPersistenceError("truncated CBT payload: " + path);
    }

    const uint64_t actual_payload_checksum =
        persistence::fnv1a64(payload.data(), payload.size());
    if (actual_payload_checksum != stored_payload_checksum) {
        return make_invalidated_engine(
            RecoveryStatus::ChecksumInvalidated,
            "payload checksum mismatch; forcing full resynchronization");
    }

    PayloadReader reader(payload);
    const uint64_t decoded_volume_size = reader.readU64();
    const uint32_t decoded_block_size = reader.readU32();
    const uint64_t decoded_snapshot_count = reader.readU64();
    if (decoded_volume_size != volume_size || decoded_block_size != block_size ||
        decoded_snapshot_count != snapshot_count) {
        throw CbtPersistenceError("CBT header/payload geometry mismatch: " + path);
    }

    auto engine = std::make_unique<CbtEngine>(decoded_volume_size, decoded_block_size);
    engine->recovery_status_ = RecoveryStatus::CleanShutdown;

    const std::vector<uint8_t> active_bytes = reader.readBytes();
    engine->active_bitmap_ =
        std::make_unique<DirtyBitmap>(DirtyBitmap::deserialize(active_bytes));

    uint64_t maximum_snapshot_id = 0;
    for (uint64_t i = 0; i < decoded_snapshot_count; ++i) {
        const uint64_t snapshot_id = reader.readU64();
        const uint64_t snapshot_volume_size = reader.readU64();
        const std::vector<uint8_t> bitmap_bytes = reader.readBytes();
        auto bitmap = std::make_unique<DirtyBitmap>(DirtyBitmap::deserialize(bitmap_bytes));

        auto snapshot = std::make_unique<Snapshot>();
        snapshot->id = snapshot_id;
        snapshot->volume_size = snapshot_volume_size;
        snapshot->bitmap = std::move(bitmap);
        engine->snapshots_.push_back(std::move(snapshot));
        maximum_snapshot_id = std::max(maximum_snapshot_id, snapshot_id);
    }

    if (!reader.atEnd()) {
        throw CbtPersistenceError("trailing bytes in CBT payload: " + path);
    }
    engine->next_snapshot_id_ = maximum_snapshot_id + 1ULL;
    return LoadResult{std::move(engine), RecoveryStatus::CleanShutdown, "clean shutdown"};
}

std::unique_ptr<CbtEngine> CbtEngine::load(const std::string& path,
                                           RecoveryStatus* recovery_status) {
    LoadResult result = loadWithStatus(path);
    if (recovery_status != nullptr) {
        *recovery_status = result.status;
    }
    return std::move(result.engine);
}

} // namespace cbt
