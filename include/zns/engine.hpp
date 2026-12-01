#pragma once

#include "zns/block_device.hpp"
#include "zns/geometry.hpp"
#include "zns/mapping_table.hpp"
#include "zns/metadata_log.hpp"
#include "zns/zone.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace zns {

class ZnsEngine {
public:
    class WriteLease {
    public:
        WriteLease(ZnsEngine& engine, uint32_t zone_id);
        ~WriteLease();

        WriteLease(const WriteLease&) = delete;
        WriteLease& operator=(const WriteLease&) = delete;
        WriteLease(WriteLease&& other) noexcept;
        WriteLease& operator=(WriteLease&& other) noexcept;

        void release() noexcept;
        uint32_t zoneId() const noexcept { return zone_id_; }
        bool active() const noexcept { return active_; }

    private:
        ZnsEngine* engine_;
        uint32_t zone_id_;
        bool active_;
    };

    static std::unique_ptr<ZnsEngine> create(
        const Geometry& geometry,
        std::shared_ptr<BlockDevice> data_device,
        std::shared_ptr<BlockDevice> metadata_device);

    static std::unique_ptr<ZnsEngine> open(
        const Geometry& geometry,
        std::shared_ptr<BlockDevice> data_device,
        std::shared_ptr<BlockDevice> metadata_device);

    ~ZnsEngine() = default;

    ZnsEngine(const ZnsEngine&) = delete;
    ZnsEngine& operator=(const ZnsEngine&) = delete;

    void sync();

    std::optional<std::vector<uint8_t>> readBlock(uint64_t lba) const;
    void writeBlock(uint64_t lba, ByteSpan data);
    void writeToZone(uint32_t zone_id, uint64_t lba, ByteSpan data);
    bool eraseBlock(uint64_t lba);

    void openZone(uint32_t zone_id,
                  ZoneOpenMode mode = ZoneOpenMode::Explicit);
    void closeZone(uint32_t zone_id);
    void finishZone(uint32_t zone_id);
    void resetZone(uint32_t zone_id, bool force = false);
    void markZoneReadOnly(uint32_t zone_id);
    void markZoneOffline(uint32_t zone_id);

    WriteLease acquireWriteLease(uint32_t zone_id);

    ZoneInfo zoneInfo(uint32_t zone_id) const;
    std::vector<ZoneInfo> zoneInfos() const;
    std::optional<MappingEntry> mappingInfo(uint64_t lba) const;
    std::vector<MappingEntry> mappingInfos() const;

    std::size_t mappingCount() const noexcept;
    uint64_t openZoneCount() const noexcept;
    uint64_t activeZoneCount() const noexcept;
    uint64_t operationCount() const noexcept;
    uint64_t syncedSequence() const noexcept;
    uint64_t superblockGeneration() const noexcept;

    const Geometry& geometry() const noexcept { return geometry_; }
    void checkInvariants() const;

private:
    friend class WriteLease;

    ZnsEngine(Geometry geometry,
              std::shared_ptr<BlockDevice> data_device,
              std::shared_ptr<BlockDevice> metadata_device);

    void validateDevices() const;
    Zone& zoneAt(uint32_t zone_id);
    const Zone& zoneAt(uint32_t zone_id) const;
    uint32_t selectEvictionCandidate(
        uint32_t excluded_zone = 0xFFFFFFFFU) const;
    void closeEvictionCandidate(TransactionRecord& transaction,
                                uint32_t candidate);
    void recordTransition(TransactionRecord& transaction, Zone& zone,
                          ZoneState next_state);
    void writeDataToLocation(const PhysicalLocation& location,
                             ByteSpan data) const;
    void clearValidBit(const PhysicalLocation& location);
    void setValidBit(const PhysicalLocation& location);
    void rebuildValidBitmaps();
    void applyReplayedTransaction(const TransactionRecord& transaction);
    ZoneInfo makeZoneInfo(const Zone& zone) const;
    void appendTransaction(TransactionRecord& transaction);
    uint32_t chooseAutoZone() const;
    void writeBlockInternal(uint32_t zone_id, uint64_t lba, ByteSpan data);

    Geometry geometry_;
    std::shared_ptr<BlockDevice> data_device_;
    std::shared_ptr<BlockDevice> metadata_device_;
    std::unique_ptr<MetadataLog> metadata_log_;
    MappingTable mappings_;
    std::vector<Zone> zones_;
    std::optional<uint32_t> preferred_zone_;
    uint64_t frame_sequence_ = 0;
    uint64_t allocation_sequence_ = 0;
    uint64_t operation_count_ = 0;
};

}  // namespace zns
