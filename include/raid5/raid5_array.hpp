#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <vector>

#include "raid5/block_device.hpp"
#include "raid5/journal.hpp"
#include "raid5/stripe_cache.hpp"
#include "raid5/types.hpp"

namespace raid5 {

enum class WriteStrategy : uint32_t {
    ReadModifyWrite = 0,
    ReconstructWrite = 1
};

struct StrategyDecision {
    WriteStrategy strategy = WriteStrategy::ReadModifyWrite;
    std::size_t rmw_read_io = 0;
    std::size_t rcw_read_io = 0;
    double dirty_ratio = 0.0;
};

StrategyDecision select_stripe_strategy(std::size_t dirty_blocks,
                                       std::size_t total_data_blocks,
                                       std::size_t parity_rows,
                                       uint32_t data_members);

class Raid5Array {
public:
    struct FlushStats {
        uint64_t stripe = 0;
        std::size_t dirty_blocks = 0;
        std::size_t parity_rows = 0;
        WriteStrategy strategy = WriteStrategy::ReadModifyWrite;
        StrategyDecision decision;
        uint64_t sequence = 0;
        std::size_t member_writes = 0;
    };

    struct RecoveryStats {
        std::size_t replayed_records = 0;
        uint64_t checkpoint_sequence = 0;
        std::size_t ignored_tail_bytes = 0;
        bool corrupt_frame = false;
    };

    struct RebuildStats {
        uint32_t member = 0;
        uint64_t blocks = 0;
        std::size_t bytes = 0;
    };

    Raid5Array(RaidConfig config,
               std::vector<std::shared_ptr<BlockDevice>> disks,
               IJournal& journal,
               CrashInjector* crash = nullptr);

    void writeBlocks(uint64_t logical_lba, const Bytes& data, bool sync = true);
    void writeBlock(uint64_t logical_lba, const Bytes& block);
    Bytes readBlocks(uint64_t logical_lba, uint64_t count) const;
    Bytes readBlock(uint64_t logical_lba) const;

    FlushStats flushStripe(uint64_t stripe);
    void flushAll();

    RecoveryStats recover();
    void replaceMember(uint32_t index, std::shared_ptr<BlockDevice> replacement);
    RebuildStats rebuildMember(uint32_t index);

    const RaidConfig& config() const { return config_; }
    const RaidGeometry& geometry() const { return geometry_; }
    uint32_t member_count() const { return config_.member_count(); }
    uint64_t logical_block_count() const { return config_.logical_block_count(); }
    StripeCache& stripe_cache() { return cache_; }
    CrashInjector* crash_injector() const { return crash_; }

    std::shared_ptr<BlockDevice> member(uint32_t index) const;
    std::vector<uint32_t> offline_members() const;

private:
    struct DirtyItem {
        uint64_t key = 0;
        Location location;
        Bytes data;
    };

    std::vector<std::shared_ptr<BlockDevice>> snapshot_disks() const;
    static Bytes read_device_block(const std::shared_ptr<BlockDevice>& device,
                                  uint64_t lba, std::size_t block_size);
    Bytes reconstruct_missing_block(
        uint64_t stripe, uint32_t block_in_chunk, uint32_t missing_member,
        const std::vector<std::shared_ptr<BlockDevice>>& disks) const;
    void apply_record(const JournalRecord& record);
    void write_journal_image(
        const std::vector<std::shared_ptr<BlockDevice>>& disks,
        const JournalWrite& image, std::size_t write_index);

    RaidConfig config_;
    RaidGeometry geometry_;
    std::vector<std::shared_ptr<BlockDevice>> disks_;
    IJournal& journal_;
    CrashInjector* crash_;
    StripeCache cache_;
    mutable std::shared_mutex topology_mutex_;
    std::mutex recovery_mutex_;
    std::mutex rebuild_mutex_;
};

}  // namespace raid5
