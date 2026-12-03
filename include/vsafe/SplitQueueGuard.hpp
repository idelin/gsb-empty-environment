//
// SplitQueueGuard -- verifies Virtio 1.2 Split virtqueues against untrusted
// guest-filled descriptor rings.
//
// Typical backend flow:
//   1. Build a GpaMemoryMap describing guest GPA intervals + permissions and
//      install a read callback that decodes guest memory.
//   2. Construct SplitQueueGuard(map, policy).
//   3. For each available batch call verifyAvailChain(cfg, avail_idx,
//      last_avail_idx). On ChainReport::ok(), use report.segments as the
//      authoritative DMA list and advance last_avail_idx by the consumed
//      entry count.

#pragma once

#include "vsafe/VirtqueuePolicy.hpp"
#include "vsafe/VsafeCommon.hpp"

namespace vsafe {

class GpaMemoryMap;
namespace detail {
class SegmentAuditor;
} // namespace detail

class SplitQueueGuard {
public:
    SplitQueueGuard();
    explicit SplitQueueGuard(const GpaMemoryMap& memory,
                             VirtqueuePolicy policy = VirtqueuePolicy{});

    void setMemory(const GpaMemoryMap& memory);
    void setPolicy(VirtqueuePolicy policy);
    const VirtqueuePolicy& policy() const;

    // Validates queue size, zone alignment, GPA containment/access and
    // mutual non-overlap. Returns a report with error == Ok on success.
    ChainReport validateLayout(const SplitQueueConfig& config) const;

    // Full Split processing entry point.
    //   availIdx      : current virtq_avail.idx (le16 decoded to host order).
    //   lastAvailIdx  : backend cursor of the next unconsumed avail entry,
    //                   in the same 16-bit wrapping index domain.
    // The pending count is computed modulo 2^16 and must be <= queueSize;
    // the chain head is read from avail.ring[lastAvailIdx % queueSize].
    ChainReport verifyAvailChain(const SplitQueueConfig& config,
                                 uint32_t availIdx,
                                 uint32_t lastAvailIdx) const;

    // Convenience entry that decodes virtq_avail.idx from guest memory and
    // then behaves like verifyAvailChain(). `lastAvailIdx` is the backend's
    // consumed-entry cursor in the same 16-bit wrapping domain.
    ChainReport verifyNextAvailable(const SplitQueueConfig& config,
                                   uint32_t lastAvailIdx) const;

    // Verifies a chain whose head descriptor index is already known (for
    // backends that resolve the head themselves, or for targeted checks).
    ChainReport verifyChainHead(const SplitQueueConfig& config,
                                 uint16_t headIndex) const;

    // Reads the raw virtq_avail.idx field at availableRingGpa + 2.
    bool readAvailIndex(const SplitQueueConfig& config,
                        uint16_t& availIndex) const;

private:
    GuardError checkGeometry(const SplitQueueConfig& config,
                             ChainReport& report) const;
    ChainReport runChainWalk(const SplitQueueConfig& config,
                             uint16_t headIndex) const;
    GuardError walkTable(uint64_t tableGpa, uint32_t tableCount,
                         uint32_t mainQueueSize, uint32_t startIndex,
                         bool insideIndirectTable, uint8_t depth,
                         detail::SegmentAuditor& auditor,
                         ChainReport& report) const;

    const GpaMemoryMap* memory_ = nullptr;
    VirtqueuePolicy policy_;
};

} // namespace vsafe
