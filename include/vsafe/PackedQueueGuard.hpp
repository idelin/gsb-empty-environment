//
// PackedQueueGuard -- verifies Virtio 1.2 Packed virtqueues.
//
// Packed rings merge the available/used rings into the 16-byte descriptor
// table. Chains are contiguous: a descriptor with F_NEXT is followed by the
// next ring index (i+1) % queue_size. The low two flag bits carry the
// wrap coordination: for a driver enqueue generation `wrap` the device must
// observe AVAIL == wrap and USED != wrap on every descriptor of the chain.

#pragma once

#include "vsafe/VirtqueuePolicy.hpp"
#include "vsafe/VsafeCommon.hpp"

namespace vsafe {

class GpaMemoryMap;
namespace detail {
class SegmentAuditor;
} // namespace detail

// Decoded 16-byte packed descriptor (virtq_packed_desc).
struct PackedDescriptor {
    uint64_t addr = 0;
    uint32_t len = 0;
    uint16_t id = 0;
    uint16_t flags = 0;
};

class PackedQueueGuard {
public:
    PackedQueueGuard();
    explicit PackedQueueGuard(const GpaMemoryMap& memory,
                               VirtqueuePolicy policy = VirtqueuePolicy{});

    void setMemory(const GpaMemoryMap& memory);
    void setPolicy(VirtqueuePolicy policy);
    const VirtqueuePolicy& policy() const;

    // Validates queue_size range, descriptor/event alignment, GPA containment
    // and non-overlap of descriptor ring + two event suppression areas.
    ChainReport validateLayout(const PackedQueueConfig& config) const;

    // Verifies the contiguous chain starting at ring index `headIndex` under
    // the driver wrap counter `driverWrapCounter` (0 or 1). Every ring
    // descriptor is wrap-checked; the same loop/indirect/order/GPA defenses
    // as Split are applied.
    ChainReport verifyChain(const PackedQueueConfig& config,
                            uint16_t headIndex,
                            uint32_t driverWrapCounter) const;

    // Decodes one packed descriptor record from the ring.
    bool readDescriptor(const PackedQueueConfig& config, uint16_t index,
                        PackedDescriptor& out) const;

    // Wrap-bit predicate used by the walker and exposed for backend unit checks.
    // Returns Ok iff (flags & AVAIL) == (wrap ? AVAIL : 0) and
    //             (flags & USED) != (wrap ? USED : 0).
    static GuardError checkWrapBits(uint16_t flags, uint32_t driverWrapCounter);

    // Builds the AVAIL/USED wrap bit pattern a driver writes for generation
    // `wrap`: wrap == 1 -> AVAIL set, USED clear; wrap == 0 -> inverse.
    static uint16_t wrapBitsFor(uint32_t driverWrapCounter);

private:
    GuardError checkGeometry(const PackedQueueConfig& config,
                             ChainReport& report) const;
    ChainReport runChainWalk(const PackedQueueConfig& config,
                             uint16_t headIndex, uint32_t wrap) const;
    GuardError walkPackedTable(uint64_t tableGpa, uint32_t tableCount,
                                uint32_t mainQueueSize, uint32_t startIndex,
                                uint32_t wrap, bool checkWrap,
                                bool insideIndirectTable, uint8_t depth,
                                detail::SegmentAuditor& auditor,
                                ChainReport& report) const;

    const GpaMemoryMap* memory_ = nullptr;
    VirtqueuePolicy policy_;
};

} // namespace vsafe
