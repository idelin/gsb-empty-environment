#include "zns/metadata_log.hpp"

#include "zns/crc32c.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

namespace zns {

namespace {

constexpr std::size_t kSuperblockRecordBytes =
    MetadataLog::kSuperblockRecordBytes;
constexpr std::size_t kSuperblockCrcOffset =
    MetadataLog::kSuperblockCrcOffset;
constexpr uint32_t kFrameHeaderSize = MetadataLog::kFrameHeaderSize;
constexpr uint32_t kFrameMagic = MetadataLog::kFrameMagic;
constexpr uint16_t kFrameVersion = MetadataLog::kFrameVersion;

uint16_t readLittleEndian16(const uint8_t* pointer) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(pointer[0]) |
                                 (static_cast<uint16_t>(pointer[1]) << 8));
}

uint32_t readLittleEndian32(const uint8_t* pointer) noexcept {
    return static_cast<uint32_t>(pointer[0]) |
           (static_cast<uint32_t>(pointer[1]) << 8) |
           (static_cast<uint32_t>(pointer[2]) << 16) |
           (static_cast<uint32_t>(pointer[3]) << 24);
}

uint64_t readLittleEndian64(const uint8_t* pointer) noexcept {
    uint64_t value = 0;
    for (int index = 0; index < 8; ++index) {
        value |= static_cast<uint64_t>(pointer[index]) << (8 * index);
    }
    return value;
}

void writeLittleEndian16(std::vector<uint8_t>& buffer, uint16_t value) {
    buffer.push_back(static_cast<uint8_t>(value & 0xFFU));
    buffer.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
}

void writeLittleEndian32(std::vector<uint8_t>& buffer, uint32_t value) {
    for (int index = 0; index < 4; ++index) {
        buffer.push_back(
            static_cast<uint8_t>((value >> (8 * index)) & 0xFFU));
    }
}

void writeLittleEndian64(std::vector<uint8_t>& buffer, uint64_t value) {
    for (int index = 0; index < 8; ++index) {
        buffer.push_back(
            static_cast<uint8_t>((value >> (8 * index)) & 0xFFU));
    }
}

uint32_t checkedCount32(std::size_t count, const char* description) {
    if (count > static_cast<std::size_t>(std::numeric_limits<uint32_t>::max())) {
        throwError(ErrorCode::InvalidArgument, description);
    }
    return static_cast<uint32_t>(count);
}

class PayloadReader {
public:
    PayloadReader(const uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    uint8_t readU8() {
        require(1);
        return data_[position_++];
    }

    uint32_t readU32() {
        require(4);
        uint32_t value = readLittleEndian32(data_ + position_);
        position_ += 4;
        return value;
    }

    uint64_t readU64() {
        require(8);
        uint64_t value = readLittleEndian64(data_ + position_);
        position_ += 8;
        return value;
    }

private:
    void require(std::size_t length) const {
        if (position_ > size_ || size_ - position_ < length) {
            throwError(ErrorCode::CorruptMetadata,
                       "incomplete metadata record payload");
        }
    }

    const uint8_t* data_;
    std::size_t size_;
    std::size_t position_ = 0;
};

}  // namespace

std::vector<uint8_t> encodeSuperblockRecord(
    const SuperblockCheckpoint& checkpoint) {
    std::vector<uint8_t> record;
    record.reserve(kSuperblockRecordBytes);
    record.insert(record.end(), {'Z', 'N', 'S', 'Z', 'S', 'B', '0', '1'});
    writeLittleEndian32(record, kSuperblockRecordBytes);
    writeLittleEndian32(record, 1U);
    writeLittleEndian64(record, checkpoint.generation);
    writeLittleEndian64(record, checkpoint.committed_sequence);
    writeLittleEndian64(record, checkpoint.committed_frame_count);
    writeLittleEndian64(record, checkpoint.committed_segment_sectors);
    writeLittleEndian32(record, checkpoint.geometry.sector_size);
    writeLittleEndian32(record, checkpoint.geometry.block_size);
    writeLittleEndian32(record, checkpoint.geometry.zone_count);
    writeLittleEndian32(record, checkpoint.geometry.zone_capacity_sectors);
    writeLittleEndian32(record, checkpoint.geometry.max_open_zones);
    writeLittleEndian32(record, checkpoint.geometry.max_active_zones);
    writeLittleEndian32(record, checkpoint.geometry.metadata_segment_sectors);
    writeLittleEndian32(record, 0U);
    while (record.size() < kSuperblockCrcOffset) {
        record.push_back(0U);
    }
    const uint32_t crc = crc32c(record.data(), kSuperblockCrcOffset);
    writeLittleEndian32(record, crc);
    if (record.size() != kSuperblockRecordBytes) {
        throwError(ErrorCode::InvariantViolation, "superblock record size changed");
    }
    return record;
}

bool decodeSuperblockRecord(const uint8_t* record, std::size_t record_size,
                           SuperblockCheckpoint& checkpoint) {
    if (record == nullptr || record_size < kSuperblockRecordBytes) {
        return false;
    }
    static const uint8_t kMagic[8] = {'Z', 'N', 'S', 'Z', 'S', 'B', '0', '1'};
    if (std::memcmp(record, kMagic, sizeof(kMagic)) != 0) {
        return false;
    }
    if (readLittleEndian32(record + 8) != kSuperblockRecordBytes) {
        return false;
    }
    if (readLittleEndian32(record + 12) != 1U) {
        return false;
    }
    const uint32_t stored_crc =
        readLittleEndian32(record + kSuperblockCrcOffset);
    const uint32_t actual_crc = crc32c(record, kSuperblockCrcOffset);
    if (stored_crc != actual_crc) {
        return false;
    }

    SuperblockCheckpoint decoded;
    decoded.generation = readLittleEndian64(record + 16);
    decoded.committed_sequence = readLittleEndian64(record + 24);
    decoded.committed_frame_count = readLittleEndian64(record + 32);
    decoded.committed_segment_sectors = readLittleEndian64(record + 40);
    decoded.geometry.sector_size = readLittleEndian32(record + 48);
    decoded.geometry.block_size = readLittleEndian32(record + 52);
    decoded.geometry.zone_count = readLittleEndian32(record + 56);
    decoded.geometry.zone_capacity_sectors = readLittleEndian32(record + 60);
    decoded.geometry.max_open_zones = readLittleEndian32(record + 64);
    decoded.geometry.max_active_zones = readLittleEndian32(record + 68);
    decoded.geometry.metadata_segment_sectors = readLittleEndian32(record + 72);
    checkpoint = decoded;
    return true;
}

std::vector<uint8_t> encodeTransactionFrame(
    const TransactionRecord& transaction, uint32_t sector_size) {
    if (sector_size == 0U) {
        throwError(ErrorCode::InvalidArgument, "sector_size must be nonzero");
    }

    std::vector<uint8_t> payload;
    const uint32_t mapping_count =
        checkedCount32(transaction.mappings.size(), "too many mapping deltas");
    writeLittleEndian32(payload, mapping_count);
    for (const MappingDeltaRecord& delta : transaction.mappings) {
        payload.push_back(delta.deleted ? 1U : 0U);
        writeLittleEndian64(payload, delta.lba);
        writeLittleEndian32(payload, delta.location.zone_id);
        writeLittleEndian32(payload, delta.location.sector);
        writeLittleEndian32(payload, delta.location.block_sectors);
        writeLittleEndian64(payload, delta.allocation_sequence);
    }

    const uint32_t event_count =
        checkedCount32(transaction.zone_events.size(), "too many zone events");
    writeLittleEndian32(payload, event_count);
    for (const ZoneEventRecord& event : transaction.zone_events) {
        writeLittleEndian32(payload, event.zone_id);
        payload.push_back(static_cast<uint8_t>(event.old_state));
        payload.push_back(static_cast<uint8_t>(event.new_state));
        writeLittleEndian64(payload, event.wp_sectors_after);
        writeLittleEndian32(payload, event.valid_blocks_after);
    }

    const uint32_t payload_size = checkedCount32(payload.size(), "frame too large");
    const uint64_t total_size64 =
        static_cast<uint64_t>(kFrameHeaderSize) + payload_size + 4U;
    if (total_size64 > std::numeric_limits<uint32_t>::max()) {
        throwError(ErrorCode::MetadataFull, "transaction frame is too large");
    }
    const uint32_t total_size = static_cast<uint32_t>(total_size64);
    const uint32_t frame_sectors = static_cast<uint32_t>(
        (total_size + sector_size - 1U) / sector_size);
    const std::size_t frame_bytes =
        static_cast<std::size_t>(frame_sectors) * sector_size;

    std::vector<uint8_t> frame;
    frame.reserve(frame_bytes);
    writeLittleEndian32(frame, kFrameMagic);
    writeLittleEndian16(frame, kFrameVersion);
    writeLittleEndian16(frame, kFrameHeaderSize);
    writeLittleEndian32(frame, total_size);
    writeLittleEndian32(frame, frame_sectors);
    writeLittleEndian32(frame, payload_size);
    writeLittleEndian64(frame, transaction.sequence);
    writeLittleEndian32(frame, 1U);
    writeLittleEndian32(frame, 0U);
    writeLittleEndian32(frame, 0U);
    if (frame.size() != kFrameHeaderSize) {
        throwError(ErrorCode::InvariantViolation, "frame header layout changed");
    }
    frame.insert(frame.end(), payload.begin(), payload.end());
    const uint32_t crc = crc32c(frame.data(), frame.size());
    writeLittleEndian32(frame, crc);
    while (frame.size() < frame_bytes) {
        frame.push_back(0U);
    }
    return frame;
}

TransactionRecord decodeTransactionFrame(const uint8_t* frame_bytes,
                                         std::size_t frame_size,
                                         uint32_t sector_size) {
    if (frame_bytes == nullptr || frame_size < kFrameHeaderSize ||
        sector_size == 0U) {
        throwError(ErrorCode::CorruptMetadata, "frame buffer is too small");
    }
    if (readLittleEndian32(frame_bytes) != kFrameMagic ||
        readLittleEndian16(frame_bytes + 4) != kFrameVersion ||
        readLittleEndian16(frame_bytes + 6) != kFrameHeaderSize) {
        throwError(ErrorCode::CorruptMetadata, "bad transaction frame header");
    }
    const uint32_t total_size = readLittleEndian32(frame_bytes + 8);
    const uint32_t frame_sectors = readLittleEndian32(frame_bytes + 12);
    const uint32_t payload_size = readLittleEndian32(frame_bytes + 16);
    const uint64_t sequence = readLittleEndian64(frame_bytes + 20);
    const std::size_t crc_offset =
        static_cast<std::size_t>(kFrameHeaderSize) + payload_size;
    const uint64_t expected_frame_size64 =
        static_cast<uint64_t>(frame_sectors) * sector_size;
    const uint32_t expected_total =
        kFrameHeaderSize + payload_size + 4U;
    if (expected_total != total_size || crc_offset + 4U != total_size ||
        expected_frame_size64 > frame_size ||
        total_size > expected_frame_size64) {
        throwError(ErrorCode::CorruptMetadata, "inconsistent frame length");
    }
    const uint32_t stored_crc = readLittleEndian32(frame_bytes + crc_offset);
    const uint32_t actual_crc = crc32c(frame_bytes, crc_offset);
    if (stored_crc != actual_crc) {
        throwError(ErrorCode::CorruptMetadata, "transaction frame CRC mismatch");
    }

    PayloadReader reader(frame_bytes + kFrameHeaderSize, payload_size);
    TransactionRecord transaction;
    transaction.sequence = sequence;
    const uint32_t mapping_count = reader.readU32();
    if (mapping_count > 4096U) {
        throwError(ErrorCode::CorruptMetadata, "implausible mapping count");
    }
    transaction.mappings.reserve(mapping_count);
    for (uint32_t index = 0; index < mapping_count; ++index) {
        MappingDeltaRecord delta;
        delta.deleted = reader.readU8() != 0U;
        delta.lba = reader.readU64();
        delta.location.zone_id = reader.readU32();
        delta.location.sector = reader.readU32();
        delta.location.block_sectors = reader.readU32();
        delta.allocation_sequence = reader.readU64();
        transaction.mappings.push_back(delta);
    }

    const uint32_t event_count = reader.readU32();
    if (event_count > 256U) {
        throwError(ErrorCode::CorruptMetadata, "implausible zone event count");
    }
    transaction.zone_events.reserve(event_count);
    for (uint32_t index = 0; index < event_count; ++index) {
        ZoneEventRecord event;
        event.zone_id = reader.readU32();
        event.old_state = static_cast<ZoneState>(reader.readU8());
        event.new_state = static_cast<ZoneState>(reader.readU8());
        event.wp_sectors_after = reader.readU64();
        event.valid_blocks_after = reader.readU32();
        transaction.zone_events.push_back(event);
    }
    return transaction;
}

MetadataLog::MetadataLog(Geometry geometry,
                         std::shared_ptr<BlockDevice> device)
    : geometry_(geometry),
      device_(std::move(device)),
      segment_start_sector_(Geometry::kSegmentStartLba),
      segment_capacity_sectors_(geometry.metadata_segment_sectors) {
    geometry_.validate();
    if (!device_) {
        throwError(ErrorCode::InvalidArgument, "metadata device is null");
    }
    if (device_->sectorSize() != geometry_.sector_size) {
        throwError(ErrorCode::GeometryMismatch,
                   "metadata device sector size does not match geometry");
    }
    if (device_->sectorCount() < geometry_.metadata_sector_count()) {
        throwError(ErrorCode::OutOfRange, "metadata device is too small");
    }
}

std::unique_ptr<MetadataLog> MetadataLog::initialize(
    const Geometry& geometry, std::shared_ptr<BlockDevice> device) {
    auto log = std::unique_ptr<MetadataLog>(
        new MetadataLog(geometry, std::move(device)));
    SuperblockCheckpoint checkpoint;
    checkpoint.generation = 1;
    checkpoint.geometry = geometry;
    checkpoint.active_slot = 0;
    log->checkpoint_ = checkpoint;
    log->generation_ = 1;
    log->active_slot_ = 0;
    log->writeSuperblock(0, checkpoint);
    checkpoint.active_slot = 1;
    log->writeSuperblock(1, checkpoint);
    log->device_->sync();
    return log;
}

SuperblockCheckpoint MetadataLog::loadValidSuperblock() const {
    SuperblockCheckpoint best;
    bool found = false;
    for (uint32_t slot = 0; slot < Geometry::kSuperblockSlotCount; ++slot) {
        std::vector<uint8_t> sector(geometry_.sector_size, 0);
        device_->readSectors(slot, sector.data(), 1);
        SuperblockCheckpoint candidate;
        if (!decodeSuperblockRecord(sector.data(), sector.size(), candidate)) {
            continue;
        }
        if (!(candidate.geometry == geometry_)) {
            throwError(ErrorCode::GeometryMismatch,
                       "superblock geometry does not match requested geometry");
        }
        candidate.active_slot = slot;
        if (!found || candidate.generation > best.generation) {
            best = candidate;
            found = true;
        }
    }
    if (!found) {
        throwError(ErrorCode::CorruptMetadata,
                   "no valid dual-buffer superblock found");
    }
    return best;
}

void MetadataLog::replayCommitted(
    const SuperblockCheckpoint& checkpoint,
    const std::function<void(const TransactionRecord&)>& sink) {
    uint64_t cursor_sectors = 0;
    for (uint64_t frame_index = 0;
         frame_index < checkpoint.committed_frame_count; ++frame_index) {
        std::vector<uint8_t> header(geometry_.sector_size, 0);
        device_->readSectors(segment_start_sector_ + cursor_sectors,
                             header.data(), 1);
        if (readLittleEndian32(header.data()) != kFrameMagic ||
            readLittleEndian16(header.data() + 6) != kFrameHeaderSize) {
            throwError(ErrorCode::CorruptMetadata,
                       "committed mapping frame header is corrupt");
        }
        const uint32_t frame_sectors = readLittleEndian32(header.data() + 12);
        if (frame_sectors == 0U ||
            cursor_sectors + frame_sectors > segment_capacity_sectors_) {
            throwError(ErrorCode::CorruptMetadata,
                       "committed mapping frame exceeds segment");
        }
        std::vector<uint8_t> frame(
            static_cast<std::size_t>(frame_sectors) * geometry_.sector_size, 0);
        device_->readSectors(segment_start_sector_ + cursor_sectors,
                             frame.data(), frame_sectors);
        TransactionRecord transaction =
            decodeTransactionFrame(frame.data(), frame.size(), geometry_.sector_size);
        sink(transaction);
        cursor_sectors += frame_sectors;
    }
    if (cursor_sectors != checkpoint.committed_segment_sectors) {
        throwError(ErrorCode::CorruptMetadata,
                   "superblock segment extent does not match replayed frames");
    }
    cursor_sector_ = cursor_sectors;
}

std::unique_ptr<MetadataLog> MetadataLog::open(
    const Geometry& geometry,
    std::shared_ptr<BlockDevice> device,
    const std::function<void(const TransactionRecord&)>& replay_sink) {
    auto log = std::unique_ptr<MetadataLog>(
        new MetadataLog(geometry, std::move(device)));
    const SuperblockCheckpoint checkpoint = log->loadValidSuperblock();
    log->checkpoint_ = checkpoint;
    log->generation_ = checkpoint.generation;
    log->active_slot_ = checkpoint.active_slot;
    log->frame_count_ = checkpoint.committed_frame_count;
    log->last_sequence_ = checkpoint.committed_sequence;
    log->replayCommitted(checkpoint, replay_sink);
    return log;
}

void MetadataLog::writeSuperblock(uint32_t slot,
                                  const SuperblockCheckpoint& checkpoint) const {
    const std::vector<uint8_t> record = encodeSuperblockRecord(checkpoint);
    std::vector<uint8_t> sector(geometry_.sector_size, 0);
    std::memcpy(sector.data(), record.data(), record.size());
    device_->writeSectors(static_cast<uint64_t>(slot), sector.data(), 1);
}

void MetadataLog::append(const TransactionRecord& transaction) {
    const std::vector<uint8_t> frame =
        encodeTransactionFrame(transaction, geometry_.sector_size);
    const uint32_t frame_sectors = static_cast<uint32_t>(
        frame.size() / static_cast<std::size_t>(geometry_.sector_size));
    if (frame.size() !=
        static_cast<std::size_t>(frame_sectors) * geometry_.sector_size) {
        throwError(ErrorCode::InvariantViolation, "frame is not sector padded");
    }
    if (cursor_sector_ + static_cast<uint64_t>(frame_sectors) >
        segment_capacity_sectors_) {
        throwError(ErrorCode::MetadataFull, "incremental mapping segment is full");
    }
    device_->writeSectors(segment_start_sector_ + cursor_sector_,
                         frame.data(), frame_sectors);
    cursor_sector_ += frame_sectors;
    ++frame_count_;
    last_sequence_ = transaction.sequence;
}

void MetadataLog::commit() {
    if (generation_ == std::numeric_limits<uint64_t>::max()) {
        throwError(ErrorCode::InvalidArgument, "superblock generation overflow");
    }
    const uint32_t target_slot = active_slot_ == 0U ? 1U : 0U;
    SuperblockCheckpoint checkpoint;
    checkpoint.generation = generation_ + 1U;
    checkpoint.committed_sequence = last_sequence_;
    checkpoint.committed_frame_count = frame_count_;
    checkpoint.committed_segment_sectors = cursor_sector_;
    checkpoint.geometry = geometry_;
    checkpoint.active_slot = target_slot;
    writeSuperblock(target_slot, checkpoint);
    device_->flush();
    generation_ = checkpoint.generation;
    active_slot_ = target_slot;
    checkpoint_ = checkpoint;
}

}  // namespace zns
