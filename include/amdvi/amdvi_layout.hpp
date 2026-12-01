#ifndef AMDVI_LAYOUT_HPP
#define AMDVI_LAYOUT_HPP

#include <cstdint>

// Architectural bit layouts for the AMD I/O Virtualization Technology
// (AMD-Vi / IOMMU). All constants follow the little-endian on-wire encoding
// of a 256-bit Device Table Entry, 64-bit I/O page-table entries and 128-bit
// Interrupt Remapping Table Entries.
namespace amdvi {
inline namespace layout {

constexpr unsigned kDteSizeBytes = 32;
constexpr unsigned kPteSizeBytes = 8;
constexpr unsigned kIrteSizeBytes = 16;
constexpr unsigned kPageShift = 12;
constexpr uint64_t kPageSize = 0x1000ULL;
constexpr unsigned kPteEntriesPerTable = 512;
constexpr unsigned kAddressFieldBits = 40; // PTE/DTE pointer field width

constexpr uint32_t maskRange32(unsigned lo, unsigned hi) {
    const unsigned width = hi - lo + 1u;
    return static_cast<uint32_t>((0xFFFFFFFFu >> (32u - width)) << lo);
}

constexpr uint64_t maskRange64(unsigned lo, unsigned hi) {
    const unsigned width = hi - lo + 1u;
    return (0xFFFFFFFFFFFFFFFFULL >> (64u - width)) << lo;
}

// ---------------------------------------------------------------------------
// Device Table Entry (256 bits, eight 32-bit dwords d0..d7)
// ---------------------------------------------------------------------------
namespace dte {
// Dword 0
constexpr unsigned d0Valid = 0;          // V
constexpr unsigned d0Translation = 1;    // TV
constexpr unsigned d0Exclusion = 8;      // EX
constexpr unsigned d0InterruptValid = 12; // IV
constexpr uint32_t d0ReservedMask =
    maskRange32(4, 7) | maskRange32(10, 11) | maskRange32(13, 31);

// Dword 1
constexpr uint32_t d1ModeMask = maskRange32(0, 2); // Mode 0..6, 7 reserved
constexpr uint32_t d1ReservedMask = maskRange32(3, 31);
constexpr unsigned dMaxMode = 6;

// Dword 2/3: I/O page-table root pointer (40-bit field, address bits 12..51)
constexpr uint32_t d3RootHighMask = maskRange32(0, 7);
constexpr uint32_t d3ReservedMask = maskRange32(8, 31);

// Dword 4
constexpr uint32_t d4DomainMask = maskRange32(0, 15);

// Dword 5
constexpr unsigned d5GuestVirtual = 0; // GV
constexpr uint32_t d5ReservedMask = maskRange32(1, 31);

// Dword 6 (GV = 0): IntCtl[1:0], IRT root address bits 12..31 in bits 2..21
constexpr uint32_t d6IntCtlMask = maskRange32(0, 1);
constexpr unsigned d6IrtLowShift = 2;
constexpr uint32_t d6IrtLowMask = maskRange32(2, 21);
constexpr uint32_t d6ReservedNoGuestMask = maskRange32(22, 31);
// Dword 6 (GV = 1): GCR root address bits 28..51
constexpr uint32_t d6ReservedGuestMask = maskRange32(24, 31);

// Dword 7 (GV = 0): IRT root address bits 32..47 in bits 0..15
constexpr uint32_t d7IrtHighMask = maskRange32(0, 15);
constexpr uint32_t d7ReservedNoGuestMask = maskRange32(16, 31);
constexpr uint32_t d7ReservedGuestMask = maskRange32(12, 31);

enum IntCtl : uint32_t {
    kIntCtlLegacyPassThrough = 0,
    kIntCtlBasicIrte = 1,
    kIntCtlVapicIrte = 2,
    kIntCtlReserved = 3,
};
} // namespace dte

// ---------------------------------------------------------------------------
// I/O page-table entry (64 bits)
// ---------------------------------------------------------------------------
namespace pte {
constexpr unsigned bitPresent = 0;  // P
constexpr unsigned bitIoRead = 1;   // IR
constexpr unsigned bitIoWrite = 2;  // IW
constexpr unsigned bitReserved0 = 3;
constexpr unsigned nextLevelShift = 5;
constexpr uint64_t nextLevelMask = maskRange64(5, 8);
constexpr uint64_t reservedMask =
    maskRange64(3, 3) | maskRange64(9, 10);
constexpr uint64_t addressFieldMask = maskRange64(12, 51);
constexpr unsigned addressShift = 12;
} // namespace pte

// ---------------------------------------------------------------------------
// Interrupt Remapping Table Entry (128 bits, dwords d0..d3)
// ---------------------------------------------------------------------------
namespace irte {
// Shared / basic format, dword 0
constexpr unsigned b0RemapEn = 0;
constexpr unsigned b0IntTypeShift = 15;
constexpr uint32_t b0IntTypeMask = maskRange32(15, 16);
constexpr unsigned b0DestinationMode = 17; // DM
constexpr unsigned b0PassPostWrite = 19;   // PassPW
constexpr uint32_t b0BasicReservedMask =
    maskRange32(2, 9) | maskRange32(18, 18) | maskRange32(20, 31);

// VAPIC format, dword 0
constexpr unsigned v0SysMgt = 10;
// GA-mode d0: defined bits are RemapEn(0), SysMgt(10), PassPW(19).
constexpr uint32_t v0VapicReservedMask =
    maskRange32(1, 9) | maskRange32(11, 18) | maskRange32(20, 31);

// Basic dword 1: vector in bits 0..7, bits 8..31 reserved
constexpr uint32_t b1VectorMask = maskRange32(0, 7);
constexpr uint32_t b1ReservedMask = maskRange32(8, 31);

// Destination ID: dword 2 bits 0..7, dword 3 bits 0..15 (24 bits total)
constexpr uint32_t b2DestLowMask = maskRange32(0, 7);
constexpr uint32_t b2ReservedMask = maskRange32(8, 31);
constexpr uint32_t b3DestHighMask = maskRange32(0, 15);
constexpr uint32_t b3ReservedMask = maskRange32(16, 31);

// VAPIC dword 1: bits 0..11 reserved (vector/rsvd), GA_TAG in 12..31
constexpr uint32_t v1ReservedMask = maskRange32(0, 11);
// VAPIC high qword: vector(8) rsvd(4) ga_root_ptr(40) rsvd(4) destination(8)
// dword 2 holds GA root bits 0..31 (raw field), dword 3 holds GA root
// bits 32..39 in its low 8 bits; bits 8..11 reserved, 12..19 destination.
constexpr uint32_t v3GaHighMask = maskRange32(0, 7);
constexpr uint32_t v3ReservedMask = maskRange32(8, 11);
constexpr unsigned v3GaFieldShift = 12;

constexpr unsigned intTypeFixed = 0;
constexpr unsigned intTypeArbitrated = 1;
} // namespace irte

} // namespace layout
} // namespace amdvi

#endif
