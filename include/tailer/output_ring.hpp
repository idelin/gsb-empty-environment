#pragma once

#include "tailer/batch_codec.hpp"
#include "tailer/disk_ring.hpp"
#include "tailer/ring_buffer.hpp"
#include "tailer/types.hpp"

#include <memory>
#include <string>

namespace tailer {

/// Two-tier delivery ring: a hot in-memory RingBuffer of batches backed by a
/// persistent DiskRingBuffer (real file or simulated disk).
///
/// Ordering rule: while the disk tier holds records, every new batch is
/// appended to the disk tier; consumers always drain the memory ring first and
/// then the disk ring, so FIFO order is preserved across tiers. When both tiers
/// are full, push fails and the caller applies backpressure (no loss).
class TieredOutputRing {
public:
    TieredOutputRing(std::size_t memoryCapacity,
                     std::shared_ptr<IDiskStore> diskStore,
                     std::size_t diskSlotCount, std::size_t diskSlotBytes)
        : memory_(memoryCapacity),
          disk_(std::move(diskStore), diskSlotCount, diskSlotBytes) {}

    /// Enqueue a batch. Returns false when both tiers are full; the caller
    /// keeps the batch and retries later (no data loss under backpressure).
    bool push(const Batch& batch) {
        if (!diskActive_) {
            if (memory_.push(batch)) return true;
            // Memory ring full: spill this batch to the disk tier and stay in
            // spill mode until the disk tier is fully drained.
            diskActive_ = true;
            ++spillEvents_;
            return pushToDisk(batch);
        }
        ++spillEvents_;
        return pushToDisk(batch);
    }

    bool pop(Batch& out) {
        if (!memory_.empty()) return memory_.pop(out);
        if (disk_.size() > 0U) {
            std::string record;
            if (!disk_.pop(record)) return false;
            if (!decodeBatch(record, out)) return false;
            if (disk_.empty()) diskActive_ = false;
            return true;
        }
        diskActive_ = false;
        return false;
    }

    std::size_t memorySize() const { return memory_.size(); }
    std::size_t diskSize() const { return disk_.size(); }
    std::size_t size() const { return memory_.size() + disk_.size(); }
    bool empty() const { return memory_.empty() && disk_.empty(); }
    bool diskActive() const { return diskActive_; }
    std::uint64_t spillCount() const { return spillEvents_; }

    RingBuffer<Batch>& memoryRing() { return memory_; }
    DiskRingBuffer& diskRing() { return disk_; }

private:
    bool pushToDisk(const Batch& batch) {
        std::string record = encodeBatch(batch);
        return disk_.push(record);
    }

    RingBuffer<Batch> memory_;
    DiskRingBuffer disk_;
    bool diskActive_ = false;
    std::uint64_t spillEvents_ = 0;
};

}  // namespace tailer
