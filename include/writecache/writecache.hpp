#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace writecache {

inline constexpr uint32_t kSectorSize = 512U;
inline constexpr uint32_t kInvalidSlot = 0xFFFFFFFFU;

enum class Status : uint8_t {
    Ok = 0,
    InvalidArgument,
    NotOpen,
    IoError,
    NoSpace,
    CorruptCache,
    InternalError
};

const char* statusName(Status status);

enum class SlotState : uint32_t {
    Free = 0,
    Dirty = 1,
    Committed = 2,
    Obsolete = 3,
    Writeback = 4
};

enum class OrderingMode : uint8_t {
    StrictEpoch = 0,
    LbaOnly = 1
};

struct Config {
    uint32_t slot_count = 256U;
    uint32_t high_watermark = 192U;
    uint32_t low_watermark = 64U;
    OrderingMode ordering = OrderingMode::StrictEpoch;
    uint32_t max_writeback_slots = 0U;
};

struct WriteOptions {
    bool fua = false;
};

struct WriteResult {
    Status status = Status::Ok;
    uint64_t seq = 0;
    uint64_t epoch = 0;
    uint32_t slot_index = kInvalidSlot;
};

struct SlotInfo {
    bool found = false;
    uint32_t index = kInvalidSlot;
    uint64_t lba = 0;
    uint64_t seq = 0;
    uint64_t epoch = 0;
    SlotState state = SlotState::Free;
};

struct SlotRecord {
    SlotState state = SlotState::Free;
    uint64_t lba = 0;
    uint64_t seq = 0;
    uint64_t epoch = 0;
    uint32_t flags = 0;
};

struct Stats {
    uint64_t host_writes = 0;
    uint64_t host_write_sectors = 0;
    uint64_t read_hits = 0;
    uint64_t read_misses = 0;
    uint64_t flush_barriers = 0;
    uint64_t writeback_calls = 0;
    uint64_t writeback_batches = 0;
    uint64_t writeback_slots = 0;
    uint64_t main_flushes = 0;
    uint64_t obsolete_versions = 0;
    uint64_t watermark_triggers = 0;
    uint64_t full_reclaim_calls = 0;
    uint64_t recovery_slots_scanned = 0;
    uint64_t recovery_frames_valid = 0;
    uint64_t recovery_torn_discarded = 0;
    uint64_t recovery_superseded = 0;
    bool cache_header_valid = false;
};

struct RecoveryInfo {
    uint64_t slots_scanned = 0;
    uint64_t frames_valid = 0;
    uint64_t torn_discarded = 0;
    uint64_t superseded = 0;
    bool header_valid = false;
};

class IBlockDevice {
public:
    virtual ~IBlockDevice() = default;

    virtual bool readSectors(uint64_t lba, void* buffer, uint32_t sector_count) = 0;
    virtual bool writeSectors(uint64_t lba, const void* buffer, uint32_t sector_count) = 0;
    virtual bool flush() = 0;
    virtual uint64_t sectorCount() const = 0;
};

class ICacheMedia {
public:
    virtual ~ICacheMedia() = default;

    virtual bool readBytes(uint64_t offset, void* buffer, size_t length) = 0;
    virtual bool writeBytes(uint64_t offset, const void* buffer, size_t length) = 0;
    virtual bool flush() = 0;
    virtual uint64_t size() const = 0;
};

uint64_t cacheMediaSize(const Config& config);

std::shared_ptr<IBlockDevice> makeMemoryBlockDevice(uint64_t sector_count);
std::shared_ptr<ICacheMedia> makeMemoryCacheMedia(uint64_t size);
std::shared_ptr<IBlockDevice> makeFileBlockDevice(const std::string& path,
                                                 uint64_t sector_count,
                                                 bool create_if_missing);
std::shared_ptr<ICacheMedia> makeFileCacheMedia(const std::string& path,
                                                uint64_t size,
                                                bool create_if_missing);

class WriteCacheEngine {
public:
    WriteCacheEngine(Config config,
                    std::shared_ptr<IBlockDevice> backing_device,
                    std::shared_ptr<ICacheMedia> cache_media);
    ~WriteCacheEngine();

    WriteCacheEngine(const WriteCacheEngine&) = delete;
    WriteCacheEngine& operator=(const WriteCacheEngine&) = delete;

    Status initialize();

    WriteResult write(uint64_t lba,
                      const void* data,
                      uint32_t sector_count,
                      WriteOptions options = WriteOptions{});
    Status read(uint64_t lba, void* buffer, uint32_t sector_count);

    // Receives an application FLUSH: closes the current barrier epoch, marks
    // all older live versions committed, orders writeback by epoch and LBA,
    // and flushes the backing device before releasing slots.
    Status flush();

    // Only performs the durable barrier/epoch transition. Useful when an
    // external scheduler explicitly controls writeback.
    Status recordFlushBarrier();

    Status writeback(uint32_t max_slots = 0U, uint32_t* written = nullptr);
    Status writebackAll();

    SlotInfo inspect(uint64_t lba) const;
    uint32_t mappingCount() const;
    uint32_t freeSlotCount() const;
    uint32_t reusableSlotCount() const;
    uint64_t currentEpoch() const;
    uint64_t sequenceCount() const;
    Stats stats() const;
    RecoveryInfo recoveryInfo() const;
    const Config& config() const;

private:
    struct Slot {
        bool present = false;
        SlotRecord record{};
        std::array<uint8_t, kSectorSize> data{};
    };

    struct Candidate {
        uint32_t slot_index = kInvalidSlot;
        uint64_t epoch = 0;
        uint64_t lba = 0;
        uint64_t seq = 0;
    };

    Status validateConfigLocked() const;
    Status recoverLocked();
    Status writeHeaderLocked();
    Status persistSlotFrameLocked(uint32_t slot_index);
    uint32_t allocateSlotLocked();
    uint32_t dirtyMappingCountLocked() const;
    Status writeSectorLocked(uint64_t lba, const uint8_t* sector, bool fua,
                             WriteResult& result);
    Status recordBarrierLocked();
    Status writebackLocked(uint32_t max_slots, uint32_t* written);
    Status writebackToLowWatermarkLocked();
    Status processBatchLocked(const std::vector<Candidate>& batch);
    Status drainAllLocked();

    mutable std::mutex mutex_;
    Config config_;
    std::shared_ptr<IBlockDevice> backing_;
    std::shared_ptr<ICacheMedia> cache_;
    std::vector<Slot> slots_;
    std::unordered_map<uint64_t, uint32_t> latest_map_;
    uint64_t next_seq_ = 1;
    uint64_t current_epoch_ = 1;
    bool opened_ = false;
    mutable Stats stats_;
    RecoveryInfo recovery_;
};

} // namespace writecache
