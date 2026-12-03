// VSafe -- dependency-free C++17 Virtio 1.2 descriptor verification and
// DMA defense library for VMM / user-space vhost backends.
//
// This header defines the shared error taxonomy, the validated DMA segment
// report, little-endian decode helpers and the Virtio descriptor flag bits
// (Split and Packed encodings differ, so they are kept as separate constants).

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace vsafe {

// Result code for every rejection performed by the guards.
enum class GuardError : int {
    Ok = 0,

    // Configuration / plumbing.
    NotConfigured = 1,        // No GpaMemoryMap attached.
    InvalidArgument = 2,      // Caller supplied an invalid parameter.
    IndirectNotAllowed = 3,   // Policy forbids indirect descriptors.

    // Queue geometry (rule 1).
    InvalidQueueSize = 10,    // Split: not a power of two / 0 / > max.
                              // Packed: outside [1, max].
    BadAlignment = 11,         // A ring/table base is under-aligned.
    RegionOutOfGpa = 12,       // A layout zone is not fully inside legal GPA.
    RegionAccessDenied = 13,   // A layout zone lacks the required R/W access.
    RegionsOverlap = 14,       // Descriptor / Driver / Device zones overlap.
    ReadFault = 15,            // Injected read callback failed.

    // Split available-ring accounting (rule 2).
    AvailCountExceeded = 20,  // avail_idx - last_avail_idx > queue_size.
    HeadIndexOutOfRange = 21, // Chain head index >= queue_size.
    DescriptorIndexOutOfRange = 22, // NEXT/inner index >= table count.

    // Chain integrity (rules 2 & 3).
    ChainLoop = 30,           // NEXT traversal revisits a descriptor (cycle).
    ChainTooLong = 31,        // Traversal exceeded the table descriptor count.

    // Indirect descriptor abuse (rule 2).
    IndirectNextForbidden = 40, // INDIRECT combined with NEXT.
    IndirectWriteForbidden = 41,// INDIRECT combined with WRITE.
    IndirectBadLength = 42,   // len==0 / not a multiple of 16 / too large.
    IndirectTableUnreadable = 43,// Indirect table outside readable GPA.
    IndirectNested = 44,       // INDIRECT appears inside an indirect table.

    // DMA segment audit (rules 2 & 3).
    SegmentOverflow = 50,     // addr + len wraps the 64-bit address space.
    SegmentGpaDenied = 51,    // Segment range is not backed by legal GPA.
    SegmentWriteDenied = 52,  // Device-writable segment in read-only GPA.
    ReadWriteOrderViolation = 53, // Readable segment follows a writable one.

    // Packed wrap-coordination (rule 3).
    PackedWrapMismatch = 60,  // AVAIL/USED bits disagree with driver wrap.
};

// Human-readable name for a result code (stable for diagnostics/tests).
inline const char* toString(GuardError error) {
    switch (error) {
    case GuardError::Ok: return "Ok";
    case GuardError::NotConfigured: return "NotConfigured";
    case GuardError::InvalidArgument: return "InvalidArgument";
    case GuardError::IndirectNotAllowed: return "IndirectNotAllowed";
    case GuardError::InvalidQueueSize: return "InvalidQueueSize";
    case GuardError::BadAlignment: return "BadAlignment";
    case GuardError::RegionOutOfGpa: return "RegionOutOfGpa";
    case GuardError::RegionAccessDenied: return "RegionAccessDenied";
    case GuardError::RegionsOverlap: return "RegionsOverlap";
    case GuardError::ReadFault: return "ReadFault";
    case GuardError::AvailCountExceeded: return "AvailCountExceeded";
    case GuardError::HeadIndexOutOfRange: return "HeadIndexOutOfRange";
    case GuardError::DescriptorIndexOutOfRange: return "DescriptorIndexOutOfRange";
    case GuardError::ChainLoop: return "ChainLoop";
    case GuardError::ChainTooLong: return "ChainTooLong";
    case GuardError::IndirectNextForbidden: return "IndirectNextForbidden";
    case GuardError::IndirectWriteForbidden: return "IndirectWriteForbidden";
    case GuardError::IndirectBadLength: return "IndirectBadLength";
    case GuardError::IndirectTableUnreadable: return "IndirectTableUnreadable";
    case GuardError::IndirectNested: return "IndirectNested";
    case GuardError::SegmentOverflow: return "SegmentOverflow";
    case GuardError::SegmentGpaDenied: return "SegmentGpaDenied";
    case GuardError::SegmentWriteDenied: return "SegmentWriteDenied";
    case GuardError::ReadWriteOrderViolation: return "ReadWriteOrderViolation";
    case GuardError::PackedWrapMismatch: return "PackedWrapMismatch";
    }
    return "UnknownGuardError";
}

// One authorized DMA data segment, emitted in flattened chain order.
struct DmaSegment {
    uint64_t gpa = 0;             // Guest physical start address.
    uint32_t length = 0;          // Buffer length in bytes.
    bool deviceWritable = false;  // true: device writes (VIRTQ_DESC_F_WRITE).
    uint8_t depth = 0;            // 0 = ring descriptor, 1+ = indirect table.
    uint32_t descriptorIndex = 0; // Index of the descriptor in its table.
};

// Result of a layout or chain verification. On success `segments` contains the
// exact, already-audited DMA ranges the backend may touch. On failure `error`
// identifies the violated rule and `message` carries diagnostic detail.
struct ChainReport {
    GuardError error = GuardError::Ok;
    std::string message;
    std::vector<DmaSegment> segments;
    uint32_t descriptorsChecked = 0; // Descriptor records decoded (all tables).
    uint32_t indirectTablesExpanded = 0;

    bool ok() const { return error == GuardError::Ok; }
    explicit operator bool() const { return ok(); }
};

inline ChainReport failure(GuardError error, std::string message) {
    ChainReport report;
    report.error = error;
    report.message = std::move(message);
    return report;
}

// ---------------------------------------------------------------------------
// Little-endian decode/encode for the on-wire Virtio structures.
// ---------------------------------------------------------------------------

inline uint16_t le16Decode(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) |
           static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t le32Decode(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t le64Decode(const uint8_t* p) {
    return static_cast<uint64_t>(p[0]) |
           (static_cast<uint64_t>(p[1]) << 8) |
           (static_cast<uint64_t>(p[2]) << 16) |
           (static_cast<uint64_t>(p[3]) << 24) |
           (static_cast<uint64_t>(p[4]) << 32) |
           (static_cast<uint64_t>(p[5]) << 40) |
           (static_cast<uint64_t>(p[6]) << 48) |
           (static_cast<uint64_t>(p[7]) << 56);
}

inline void le16Encode(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

inline void le32Encode(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

inline void le64Encode(uint8_t* p, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

inline bool isPowerOfTwo(uint64_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

// ---------------------------------------------------------------------------
// Virtio 1.2 descriptor flag bits. NOTE: Split and Packed assign different
// values to NEXT / WRITE / INDIRECT; the Packed low two bits are the
// AVAIL / USED wrap-coordination bits.
// ---------------------------------------------------------------------------

namespace split_desc {
constexpr uint16_t F_NEXT = 0x0001u;
constexpr uint16_t F_WRITE = 0x0002u;  // Device writes the buffer (read-only otherwise).
constexpr uint16_t F_INDIRECT = 0x0004u;
} // namespace split_desc

namespace packed_desc {
constexpr uint16_t F_AVAIL = 0x0001u; // Wrap bit: equals driver_wrap_counter.
constexpr uint16_t F_USED = 0x0002u;  // Wrap bit: equals !driver_wrap_counter.
constexpr uint16_t F_NEXT = 0x0004u;
constexpr uint16_t F_WRITE = 0x0008u;
constexpr uint16_t F_INDIRECT = 0x0010u;
} // namespace packed_desc

namespace packed_event {
constexpr uint16_t FLAG_DISABLE = 0x0001u; // Suppress events.
constexpr uint16_t FLAG_DESC = 0x0002u;     // Descriptor-offset suppression.
constexpr uint16_t OFF_WRAP_WRAP_BIT = 0x0001u;
} // namespace packed_event

} // namespace vsafe
