//
// VirtqueuePolicy -- tunable security limits and geometry rules.
//
// The defaults encode the hard constraints from the task and Virtio 1.2:
// Split queue size is a power of two in [1, 32768] with 16/2/4-byte zone
// alignment; Packed queue size is any value in [1, 32768].

#pragma once

#include <cstdint>

namespace vsafe {

struct VirtqueuePolicy {
    // Hard upper bound for every queue / indirect table entry count.
    uint32_t maxQueueSize = 32768;

    // Split-specific geometry.
    bool splitRequirePowerOfTwo = true;
    uint32_t splitDescriptorAlignment = 16; // virtq_desc is 16 bytes.
    uint32_t splitAvailableAlignment = 2;   // virtq_avail (le16 fields).
    uint32_t splitUsedAlignment = 4;         // virtq_used / used_elem (le32).

    // Packed-specific geometry.
    uint32_t packedDescriptorAlignment = 16;  // virtq_packed_desc is 16 bytes.
    uint32_t packedEventAlignment = 2;       // virtq_packed_event (two le16).

    // Include the trailing event-suppression fields when computing zone spans
    // for overlap checks: avail span 6 + 2*q (used_event), used span
    // 6 + 8*q (avail_event). This matches the Virtio size table.
    bool includeEventFieldsInSpan = true;

    // Enforce that layout zones are covered by regions granting the access
    // the device needs (desc/avail/driver-event: read; used/device-event:
    // write; packed descriptor table: read for verification).
    bool checkLayoutAccess = true;

    // Require every device-readable segment to precede every device-writable
    // segment in flattened chain order.
    bool enforceReadBeforeWrite = true;

    // Allow VIRTQ_DESC_F_INDIRECT expansion at all.
    bool allowIndirect = true;

    // Strict Packed wrap-bit validation (AVAIL == wrap, USED != wrap).
    bool strictPackedWrap = true;

    // Sanity check of the policy itself.
    bool valid() const {
        return maxQueueSize >= 1 && maxQueueSize <= 32768;
    }
};

// Geometry of one Split virtqueue as configured by the transport
// (QueueDesc / QueueDriver / QueueDevice physical addresses + queue size).
struct SplitQueueConfig {
    uint64_t descriptorTableGpa = 0; // QueueDesc:  array<virtq_desc, q>
    uint64_t availableRingGpa = 0;   // QueueDriver: virtq_avail
    uint64_t usedRingGpa = 0;        // QueueDevice: virtq_used
    uint16_t queueSize = 0;
};

// Geometry of one Packed virtqueue. The available/used rings are merged into
// the descriptor ring; QueueDriver/QueueDevice point at the event
// suppression structures.
struct PackedQueueConfig {
    uint64_t descriptorTableGpa = 0; // array<virtq_packed_desc, q>
    uint64_t driverEventGpa = 0;     // Driver Event Suppression (Driver Area)
    uint64_t deviceEventGpa = 0;     // Device Event Suppression (Device Area)
    uint16_t queueSize = 0;
};

// Byte spans of the Split zones (see VirtqueuePolicy::includeEventFieldsInSpan).
inline uint64_t splitDescriptorSpan(uint32_t queueSize) {
    return uint64_t(queueSize) * 16u;
}

inline uint64_t splitAvailableSpan(uint32_t queueSize, bool includeEventFields) {
    return includeEventFields ? (6ull + 2ull * queueSize)
                              : (4ull + 2ull * queueSize);
}

inline uint64_t splitUsedSpan(uint32_t queueSize, bool includeEventFields) {
    return includeEventFields ? (6ull + 8ull * queueSize)
                              : (4ull + 8ull * queueSize);
}

inline uint64_t packedDescriptorSpan(uint32_t queueSize) {
    return uint64_t(queueSize) * 16u;
}

// struct virtq_packed_event { le16 off_wrap; le16 flags; };
inline constexpr uint64_t packedEventSpan() { return 4; }

} // namespace vsafe
