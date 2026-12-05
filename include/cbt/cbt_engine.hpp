#pragma once

#include "cbt/dirty_bitmap.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace cbt {

class CbtEngine;

struct SnapshotInfo {
    uint64_t id = 0;
    uint64_t volume_size = 0;
    uint64_t dirty_block_count = 0;
};

struct EngineStatus {
    uint64_t volume_size = 0;
    uint32_t block_size = 0;
    uint64_t snapshot_count = 0;
    uint64_t latest_snapshot_id = 0;
    bool invalidated = false;
    RecoveryStatus recovery_status = RecoveryStatus::CleanShutdown;
};

struct LoadResult {
    std::unique_ptr<CbtEngine> engine;
    RecoveryStatus status = RecoveryStatus::CleanShutdown;
    std::string detail;
};

class CbtEngine {
public:
    CbtEngine(uint64_t volume_size, uint32_t block_size = kDefaultBlockSize);
    ~CbtEngine();

    CbtEngine(const CbtEngine&) = delete;
    CbtEngine& operator=(const CbtEngine&) = delete;
    CbtEngine(CbtEngine&&) = delete;
    CbtEngine& operator=(CbtEngine&&) = delete;

    uint64_t volumeSize() const;
    uint32_t blockSize() const;
    EngineStatus status() const;
    std::vector<SnapshotInfo> snapshots() const;

    uint64_t createSnapshot();
    bool deleteSnapshot(uint64_t snapshot_id);

    void write(uint64_t offset, uint64_t length);
    void trim(uint64_t offset, uint64_t length);
    void zeroRange(uint64_t offset, uint64_t length);
    void resizeVolume(uint64_t new_volume_size);

    DiffPlan diffSnapshots(uint64_t from_snapshot, uint64_t to_snapshot) const;
    DiffPlan diffToActive(uint64_t from_snapshot = 0) const;
    DiffPlan fullSyncPlan() const;

    bool isInvalidated() const;
    RecoveryStatus recoveryStatus() const;
    void acknowledgeFullSync();

    bool save(const std::string& path) const;
    static LoadResult loadWithStatus(const std::string& path);
    static std::unique_ptr<CbtEngine> load(
        const std::string& path,
        RecoveryStatus* recovery_status = nullptr);

private:
    struct Snapshot {
        uint64_t id = 0;
        uint64_t volume_size = 0;
        std::unique_ptr<DirtyBitmap> bitmap;
    };

    const Snapshot* findSnapshotLocked(uint64_t snapshot_id) const;
    Snapshot* findSnapshotLocked(uint64_t snapshot_id);
    DiffPlan buildDiffLocked(uint64_t from_snapshot, uint64_t to_snapshot,
                             bool include_active) const;
    DiffPlan fullSyncPlanLocked(const std::string& reason) const;
    void invalidateForRecoveryLocked(RecoveryStatus status);

    mutable std::mutex mutex_;
    uint64_t volume_size_;
    uint32_t block_size_;
    uint64_t next_snapshot_id_ = 1;
    std::vector<std::unique_ptr<Snapshot>> snapshots_;
    std::unique_ptr<DirtyBitmap> active_bitmap_;
    bool invalidated_ = false;
    RecoveryStatus recovery_status_ = RecoveryStatus::CleanShutdown;
};

} // namespace cbt
