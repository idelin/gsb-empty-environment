// Internal on-disk layout constants for the Microsoft WIM (MSWIM) format.
//
// References (format documentation / independent implementations):
//   - "Windows Vista Windows Imaging File Format (WIM)" specification
//   - Oracle VirtualBox include/iprt/formats/wim.h
//   - 7-Zip CPP/7zip/Archive/Wim/WimIn.h (corrected DIRENTRY layout)
//   - wimlib src/wim.h / src/resource.c / src/dentry.c
//
// All multi-byte integers are little-endian and structures are packed.

#ifndef WIM_AUDIT_WIM_FORMAT_H
#define WIM_AUDIT_WIM_FORMAT_H

#include <cstdint>

namespace wim_audit::format {

// ---------------------------------------------------------------------------
// WIMHeader (fixed 208 bytes, file offset 0)
// ---------------------------------------------------------------------------
constexpr std::size_t kHeaderSize = 208;                 // cbSize == 0xD0
constexpr std::size_t kMagicSize = 8;
// "MSWIM" followed by three NUL bytes: 4D 53 57 49 4D 00 00 00.
constexpr std::uint8_t kMagic[kMagicSize] = {
    0x4D, 0x53, 0x57, 0x49, 0x4D, 0x00, 0x00, 0x00};

// Field offsets inside WIMHeader.
constexpr std::size_t kOffMagic = 0x00;
constexpr std::size_t kOffCbSize = 0x08;                  // u32, must be 208
constexpr std::size_t kOffVersion = 0x0C;                 // u32, e.g. 0x00010D00
constexpr std::size_t kOffFlags = 0x10;                   // u32 dwFlags
constexpr std::size_t kOffCompressionSize = 0x14;         // u32 chunk size, 0 = none
constexpr std::size_t kOffGuid = 0x18;                    // u8[16]
constexpr std::size_t kOffPartNumber = 0x28;              // u16
constexpr std::size_t kOffTotalParts = 0x2A;              // u16
constexpr std::size_t kOffImageCount = 0x2C;              // u32

// The four RESHDR_DISK_SHORT descriptors.
constexpr std::size_t kOffRhOffsetTable = 0x30;
constexpr std::size_t kOffRhXmlData = 0x48;
constexpr std::size_t kOffRhBootMetadata = 0x60;
constexpr std::size_t kOffRhIntegrity = 0x78;
constexpr std::size_t kReshdrShortSize = 24;

// Header dwFlags bits (best-effort decode; parsing does not reject unknown
// bits).
constexpr std::uint32_t kHdrFlagCompression = 0x00000002u;
constexpr std::uint32_t kHdrFlagSpanned = 0x00000004u;
constexpr std::uint32_t kHdrFlagReadonly = 0x00000008u;
constexpr std::uint32_t kHdrFlagXpress = 0x00000010u;
constexpr std::uint32_t kHdrFlagLzx = 0x00000020u;
constexpr std::uint32_t kHdrFlagLzms = 0x00000040u;
constexpr std::uint32_t kHdrFlagWimBoot = 0x00000080u;

// ---------------------------------------------------------------------------
// RESHDR_DISK_SHORT (24 bytes), used for the four header descriptors and as
// the prefix of every lookup table record.
//
//   0x00  u8  size_in_wim[7]  -- low 56 bits of the resource size
//   0x07  u8  flags           -- RESHDR_FLAG_*
//   0x08  le64 offset         -- absolute physical file offset
//   0x10  le64 original_size  -- uncompressed size
// ---------------------------------------------------------------------------
constexpr std::size_t kReshdrOffSize7 = 0x00;
constexpr std::size_t kReshdrOffFlags = 0x07;
constexpr std::size_t kReshdrOffOffset = 0x08;
constexpr std::size_t kReshdrOffOriginalSize = 0x10;
constexpr std::uint64_t kSize56Mask = (1ULL << 56) - 1;

// RESHDR flag byte values (from the WIM specification).
constexpr std::uint8_t kReshdrFlagFree = 0x01;
constexpr std::uint8_t kReshdrFlagMetadata = 0x02;
constexpr std::uint8_t kReshdrFlagCompressed = 0x04;
constexpr std::uint8_t kReshdrFlagSpanned = 0x08;

// ---------------------------------------------------------------------------
// RESHDR_DISK lookup table record (50 packed bytes):
//   RESHDR_DISK_SHORT Base;  // 24
//   le16 PartNumber;         // 0x18
//   le32 RefCount;           // 0x1A
//   u8   Hash[20] (SHA-1);   // 0x1E
// ---------------------------------------------------------------------------
constexpr std::size_t kLookupEntrySize = 50;
constexpr std::size_t kLookupOffPartNumber = 24;
constexpr std::size_t kLookupOffRefCount = 26;
constexpr std::size_t kLookupOffHash = 30;
constexpr std::size_t kHashSize = 20;

// ---------------------------------------------------------------------------
// Compressed resource chunk table.
//
// A compressed resource payload starts with an array of n little-endian u32
// chunk offsets, one per chunk, where n = ceil(original_size /
// dwCompressionSize).  Each offset is relative to the start of the resource
// (== start of the chunk table).  The first chunk begins after the table
// (offset >= 4*n); chunk i's compressed span is
// [chunk_offset[i], chunk_offset[i+1]) and the final chunk ends at the
// resource's stored size.
// ---------------------------------------------------------------------------
constexpr std::size_t kChunkTableEntrySize = 4;

// ---------------------------------------------------------------------------
// DIRENTRY (modern/corrected layout, packed).
//
// 7-Zip's WimIn.h notes that the published specification misplaces the
// reparse/hard-link union; the corrected fixed header is 102 bytes:
//
//   0x00  le64 liLength            total size of this record in bytes
//   0x08  le32 dwAttributes        FILE_ATTRIBUTE_*
//   0x0C  le32 dwSecurityId       security table node index (-1 = none)
//   0x10  le64 liSubdirOffset      child necklace offset from metadata start
//   0x18  le64 liUnused1
//   0x20  le64 liUnused2
//   0x28  le64 liCreationTime
//   0x30  le64 liLastAccessTime
//   0x38  le64 liLastWriteTime
//   0x40  u8   bHash[20]           SHA-1 of file content
//   0x54  le32 unknown1
//   0x58  union { le64 liHardLink;
//                struct { le32 dwReparseTag; le32 dwReparseReserved; }; }
//   0x60  le16 wStreams
//   0x62  le16 wShortNameLength
//   0x64  le16 wFileNameLength      UTF-16LE name length (bytes in our samples)
//   0x66  u8   FileName[]          UTF-16LE variable-length name
//
// A directory's child entries form a "necklace": contiguous DIRENTRY
// records walked by liLength and terminated by a record with liLength == 0.
// Directory records reach their child necklace through liSubdirOffset.
// ---------------------------------------------------------------------------
constexpr std::size_t kDirEntryFixedSize = 102;  // 0x66
constexpr std::size_t kDirOffLength = 0x00;
constexpr std::size_t kDirOffAttributes = 0x08;
constexpr std::size_t kDirOffSecurityId = 0x0C;
constexpr std::size_t kDirOffSubdirOffset = 0x10;
constexpr std::size_t kDirOffHash = 0x40;
constexpr std::size_t kDirOffStreams = 0x60;
constexpr std::size_t kDirOffShortNameLength = 0x62;
constexpr std::size_t kDirOffFileNameLength = 0x64;
constexpr std::size_t kDirOffFileName = 0x66;

constexpr std::uint32_t kFileAttributeDirectory = 0x00000010u;

}  // namespace wim_audit::format

#endif  // WIM_AUDIT_WIM_FORMAT_H
