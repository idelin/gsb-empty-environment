#pragma once

#include "zns/block_device.hpp"
#include "zns/geometry.hpp"
#include "zns/mapping_table.hpp"
#include "zns/zone.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace zns {

struct MappingDeltaRecord {
    uint64_t lba = 0;
    bool deleted = false;
    PhysicalLocation location{};
    uint64_t allocation_sequence = 0;
};

struct ZoneEventRecord {
    uint32_t zone_id = 0;
    ZoneState old_state = ZoneState::Empty;
    ZoneState new_state = ZoneState::Empty;
    uint64_t wp_sectors_after = 0;
    uint32_t valid_blocks_after = 0;
};

struct TransactionRecord {
    uint64_t sequence = 0;
    std::vector<MappingDeltaRecord> mappings;
    std::vector<ZoneEventRecord> zone_events;
};

struct SuperblockCheckpoint {
    uint64_t generation = 0;
    uint64_t committed_sequence = 0;
    uint64_t committed_frame_count = 0;
    uint64_t committed_segment_sectors = 0;
    Geometry geometry{};
    uint32_t active_slot = 0;
};

class MetadataLog {
public:
    static constexpr std::size_t kSuperblockRecordBytes = 128;
    static constexpr std::size_t kSuperblockCrcOffset = 124;
    static constexpr uint32_t kFrameHeaderSize = 40;
    static constexpr uint32_t kFrameMagic = 0x474F4C5AU;
    static constexpr uint16_t kFrameVersion = 1;

    static std::unique_ptr<MetadataLog> initialize(
        const Geometry& geometry, std::shared_ptr<BlockDevice> device);

    static std::unique_ptr<MetadataLog> open(
        const Geometry& geometry,
        std::shared_ptr<BlockDevice> device,
        const std::function<void(const TransactionRecord&)>& replay_sink);

    void append(const TransactionRecord& transaction);
    void commit();

    uint64_t frameCount() const noexcept { return frame_count_; }
    uint64_t lastSequence() const noexcept { return last_sequence_; }
    uint64_t generation() const noexcept { return generation_; }
    uint32_t activeSlot() const noexcept { return active_slot_; }
    uint64_t segmentCursorSectors() const noexcept {
        return cursor_sector_;
    }
    const SuperblockCheckpoint& checkpoint() const noexcept {
        return checkpoint_;
    }

private:
    MetadataLog(Geometry geometry, std::shared_ptr<BlockDevice> device);

    void writeSuperblock(uint32_t slot,
                         const SuperblockCheckpoint& checkpoint) const;
    SuperblockCheckpoint loadValidSuperblock() const;
    void replayCommitted(
        const SuperblockCheckpoint& checkpoint,
        const std::function<void(const TransactionRecord&)>& sink);

    Geometry geometry_;
    std::shared_ptr<BlockDevice> device_;
    uint64_t segment_start_sector_;
    uint64_t segment_capacity_sectors_;
    uint64_t cursor_sector_ = 0;
    uint64_t frame_count_ = 0;
    uint64_t last_sequence_ = 0;
    uint64_t generation_ = 0;
    uint32_t active_slot_ = 0;
    SuperblockCheckpoint checkpoint_{};
};

std::vector<uint8_t> encodeTransactionFrame(
    const TransactionRecord& transaction, uint32_t sector_size);

TransactionRecord decodeTransactionFrame(const uint8_t* frame_bytes,
                                         std::size_t frame_size,
                                         uint32_t sector_size);

std::vector<uint8_t> encodeSuperblockRecord(
    const SuperblockCheckpoint& checkpoint);

bool decodeSuperblockRecord(const uint8_t* record, std::size_t record_size,
                           SuperblockCheckpoint& checkpoint);

}  // namespace zns
