#ifndef VHDX_AUDIT_VHDX_INTERNAL_HPP
#define VHDX_AUDIT_VHDX_INTERNAL_HPP

#include <cstdint>
#include <optional>
#include <string>

#include "vhdx_audit/audit.hpp"

namespace vhdx_audit::detail {

// Fixed layout of the VHDX header section (MS-VHDX section 2.1/2.2).
constexpr std::uint64_t kFileIdentifierOffset = 0x000000ULL;
constexpr std::uint64_t kHeader1Offset = 0x10000ULL;  // 64 KiB
constexpr std::uint64_t kHeader2Offset = 0x20000ULL;  // 128 KiB
constexpr std::uint64_t kRegionTable1Offset = 0x30000ULL;  // 192 KiB
constexpr std::uint64_t kRegionTable2Offset = 0x40000ULL;  // 256 KiB

constexpr std::uint64_t kHeaderSectionSize = 1ULL << 20;  // first 1 MiB
constexpr std::size_t kHeaderBlockSize = 4096;           // each Header is 4 KiB
constexpr std::size_t kRegionTableBlockSize = 64u * 1024u;
constexpr std::size_t kHeaderEntrySize = 32;
constexpr std::size_t kRegionEntrySize = 32;
constexpr std::size_t kMetadataTableHeaderSize = 32;
constexpr std::size_t kMetadataEntrySize = 32;
constexpr std::uint32_t kMaxRegionEntries = 2047;
constexpr std::uint32_t kMaxMetadataEntries = 2047;

constexpr std::uint32_t kHeaderSignature = 0x64616568u;   // "head" as LE u32 bytes
constexpr std::uint32_t kRegionSignature = 0x69676572u;   // "regi"

// Header field offsets inside a 4 KiB Header block (current MS-VHDX layout,
// confirmed by the spec field list and Microsoft OpenVMM VHDX implementation).
constexpr std::size_t kHdrSig = 0x00;
constexpr std::size_t kHdrChecksum = 0x04;
constexpr std::size_t kHdrSequence = 0x08;
constexpr std::size_t kHdrFileWriteGuid = 0x10;
constexpr std::size_t kHdrDataWriteGuid = 0x20;
constexpr std::size_t kHdrLogGuid = 0x30;
constexpr std::size_t kHdrLogVersion = 0x40;  // u16
constexpr std::size_t kHdrVersion = 0x42;    // u16, must be 1
constexpr std::size_t kHdrLogLength = 0x44;   // u32
constexpr std::size_t kHdrLogOffset = 0x48;   // u64

// Region Table header field offsets.
constexpr std::size_t kRtSig = 0x00;
constexpr std::size_t kRtChecksum = 0x04;
constexpr std::size_t kRtEntryCount = 0x08;
constexpr std::size_t kRtEntries = 0x10;

// Region Table Entry field offsets (within a 32-byte entry).
constexpr std::size_t kReGuid = 0x00;
constexpr std::size_t kReFileOffset = 0x10;  // u64
constexpr std::size_t kReLength = 0x18;      // u32
constexpr std::size_t kReRequired = 0x1C;    // u32
constexpr std::uint32_t kRegionRequiredFlag = 0x00000001u;

// Metadata table / entry field offsets.
constexpr std::size_t kMtSig = 0x00;                 // 8 bytes "metadata"
constexpr std::size_t kMtEntryCount = 0x0A;         // u16
constexpr std::size_t kMeItemId = 0x00;
constexpr std::size_t kMeOffset = 0x10;              // u32, relative to region
constexpr std::size_t kMeLength = 0x14;              // u32
constexpr std::size_t kMeFlags = 0x18;               // u32
constexpr std::uint32_t kMetaFlagIsUser = 0x1u;
constexpr std::uint32_t kMetaFlagIsVirtualDisk = 0x2u;
constexpr std::uint32_t kMetaFlagIsRequired = 0x4u;
constexpr std::uint32_t kMetadataItemMinOffset = 64u * 1024u;

// File Parameters metadata item layout.
constexpr std::size_t kFpBlockSize = 0x00;  // u32
constexpr std::size_t kFpFlags = 0x04;       // u32
constexpr std::uint32_t kFpFlagLeaveBlocksAllocated = 0x00000001u;
constexpr std::uint32_t kFpFlagHasParent = 0x00000002u;
constexpr std::uint32_t kFpFlagsKnownMask = 0x00000003u;
constexpr std::uint32_t kBlockSizeMin = 1u * 1024u * 1024u;
constexpr std::uint32_t kBlockSizeMax = 256u * 1024u * 1024u;

// BAT entry bit packing.
constexpr std::uint64_t kBatStateMask = 0x7ULL;
constexpr std::uint64_t kBatReservedMask = (0x1FFFFULL << 3);  // bits 3..19
constexpr unsigned kBatFileOffsetShift = 20;
constexpr std::uint64_t kBatFileOffsetMask = ~((1ULL << 20) - 1ULL);
constexpr std::uint64_t kBatFileOffsetMbMask = (1ULL << 44) - 1ULL;

constexpr std::uint8_t kBatStateNotPresent = 0;
constexpr std::uint8_t kBatStateUndefined = 1;
constexpr std::uint8_t kBatStateZero = 2;
constexpr std::uint8_t kBatStateUnmapped = 3;
constexpr std::uint8_t kBatStateFullyPresent = 6;
constexpr std::uint8_t kBatStatePartiallyPresent = 7;

constexpr std::uint64_t kSectorBitmapBlockBytes = 1ULL << 20;  // always 1 MiB
constexpr std::uint64_t kChunkRatioNumerator = 1ULL << 23;

// Parent Locator item layout.
constexpr std::size_t kPlHeaderSize = 20;
constexpr std::size_t kPlLocatorType = 0x00;  // 16-byte GUID
constexpr std::size_t kPlKeyValueCount = 0x12;  // u16 at offset 18
constexpr std::size_t kPleKeyOffset = 0x00;    // u32
constexpr std::size_t kPleValueOffset = 0x04; // u32
constexpr std::size_t kPleKeyLength = 0x08;    // u16 (bytes, UTF-16)
constexpr std::size_t kPleValueLength = 0x0A;  // u16 (bytes, UTF-16)
constexpr std::size_t kPlEntrySize = 12;

// Bounds-checked little-endian image reader.
class Image {
public:
    Image(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    std::size_t size() const noexcept { return size_; }
    const std::uint8_t* data() const noexcept { return data_; }

    bool hasRange(std::uint64_t offset, std::size_t length) const noexcept {
        if (offset > static_cast<std::uint64_t>(size_)) return false;
        return length <= size_ - static_cast<std::size_t>(offset);
    }

    const std::uint8_t* at(std::uint64_t offset, std::size_t length) const noexcept {
        return hasRange(offset, length) ? data_ + offset : nullptr;
    }

    std::optional<std::uint8_t> u8(std::uint64_t offset) const noexcept {
        if (!hasRange(offset, 1)) return std::nullopt;
        return data_[offset];
    }

    std::optional<std::uint16_t> u16(std::uint64_t offset) const noexcept {
        const std::uint8_t* p = at(offset, 2);
        if (p == nullptr) return std::nullopt;
        return static_cast<std::uint16_t>(p[0]) |
               static_cast<std::uint16_t>(p[1] << 8);
    }

    std::optional<std::uint32_t> u32(std::uint64_t offset) const noexcept {
        const std::uint8_t* p = at(offset, 4);
        if (p == nullptr) return std::nullopt;
        return static_cast<std::uint32_t>(p[0]) |
               (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) |
               (static_cast<std::uint32_t>(p[3]) << 24);
    }

    std::optional<std::uint64_t> u64(std::uint64_t offset) const noexcept {
        const std::uint8_t* p = at(offset, 8);
        if (p == nullptr) return std::nullopt;
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i) {
            value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
        }
        return value;
    }

    Guid guidAt(std::uint64_t offset) const noexcept {
        Guid guid;
        const std::uint8_t* p = at(offset, 16);
        if (p != nullptr) {
            for (int i = 0; i < 16; ++i) guid.bytes[i] = p[i];
        }
        return guid;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
};

void addFinding(AuditReport& report, Code code, Severity severity,
                std::string message, std::uint64_t offset = 0,
                std::string target = {});

bool intervalsOverlap(std::uint64_t startA, std::uint64_t lengthA,
                     std::uint64_t startB, std::uint64_t lengthB);

// Validators run in pipeline order; each fills its slice of the report and
// appends findings. They never throw on malformed input.
void validateFileMagic(const Image& image, AuditReport& report);
void validateHeaders(const Image& image, AuditReport& report);
void validateRegionTables(const Image& image, AuditReport& report);
void auditMetadataAndBat(const Image& image, AuditReport& report);

}  // namespace vhdx_audit::detail

#endif  // VHDX_AUDIT_VHDX_INTERNAL_HPP
