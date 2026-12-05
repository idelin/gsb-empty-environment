#pragma once

#include "gsb/types.hpp"

#include <array>
#include <vector>

namespace gsb {

// PCIe adapter HopID allocator.
//
// HopID 0 is the USB4 control channel and is permanently reserved. PCIe
// upstream/downstream adapters must use HopIDs 8..15 (8 slots). The
// allocator never hands out 0 and never reuses an in-use id.
class HopIdAllocator {
public:
    static constexpr int kControlHopId = 0;
    static constexpr int kFirstPcieHopId = 8;
    static constexpr int kLastPcieHopId = 15;
    static constexpr int kPoolSize =
        kLastPcieHopId - kFirstPcieHopId + 1; // 8

    HopIdAllocator();

    // Allocates the next free id in [8,15].
    Result<int> allocate();

    // Allocates a specific id (must be in [8,15] and currently free).
    Status allocateSpecific(int hop_id);

    // Returns an allocated id to the pool.
    Status release(int hop_id);

    bool isAllocated(int hop_id) const;
    int allocatedCount() const;
    std::vector<int> allocatedIds() const;
    void reset();

private:
    std::array<bool, 16> used_{};
    int next_search_ = kFirstPcieHopId;
};

} // namespace gsb
