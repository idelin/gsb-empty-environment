#include "cabaudit/cab_audit.h"

#include <limits>
#include <unordered_set>

namespace cabaudit {

namespace {

constexpr uint32_t kSignature = 0x4643534Du;  // "MSCF" little endian
constexpr size_t kHeaderSize = 36;
constexpr size_t kFolderSize = 8;
constexpr size_t kDataHeaderSize = 8;
constexpr uint16_t kMaxCbData = 32768u + 6144u;
constexpr uint16_t kMaxCbUncomp = 32768u;

constexpr uint16_t flagPrevCabinet = 0x0001u;
constexpr uint16_t flagNextCabinet = 0x0002u;
constexpr uint16_t flagReservePresent = 0x0004u;
constexpr uint16_t kKnownFlags =
    flagPrevCabinet | flagNextCabinet | flagReservePresent;

struct HalfOpenRange {
    uint64_t start = 0;
    uint64_t end = 0;
};

bool overlaps(const HalfOpenRange& a, const HalfOpenRange& b) {
    return a.start < b.end && b.start < a.end;
}

// Bounds-checked cursor over the little-endian cabinet image.
class Cursor {
public:
    Cursor(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    size_t position() const { return pos_; }
    bool failed() const { return failed_; }

    bool canRead(size_t bytes) const {
        return !failed_ && pos_ + bytes <= size_;
    }

    void skip(size_t bytes) {
        if (!canRead(bytes)) {
            fail();
            return;
        }
        pos_ += bytes;
    }

    uint8_t u8() {
        if (!canRead(1)) {
            fail();
            return 0;
        }
        return data_[pos_++];
    }

    uint16_t u16() {
        if (!canRead(2)) {
            fail();
            return 0;
        }
        const uint16_t low = static_cast<uint16_t>(data_[pos_]);
        const uint16_t high = static_cast<uint16_t>(data_[pos_ + 1u]);
        pos_ += 2;
        return static_cast<uint16_t>(low | static_cast<uint16_t>(high << 8));
    }

    uint32_t u32() {
        if (!canRead(4)) {
            fail();
            return 0;
        }
        uint32_t value = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            value |= static_cast<uint32_t>(data_[pos_++]) << shift;
        }
        return value;
    }

    // Reads a NUL-terminated name. Fails when no terminator exists before the
    // cabinet boundary; limit is the maximum remaining bytes to scan.
    std::string cString(size_t limit) {
        const size_t stop =
            (pos_ >= size_ || limit >= size_ - pos_) ? size_
                                                      : pos_ + limit;
        size_t end = pos_;
        while (end < stop && data_[end] != 0u) {
            ++end;
        }
        if (end >= stop) {
            fail();
            return {};
        }
        const size_t length = end - pos_;
        const char* begin = reinterpret_cast<const char*>(data_ + pos_);
        std::string result(begin, begin + length);
        pos_ = end + 1u;
        return result;
    }

private:
    void fail() { failed_ = true; }

    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
    bool failed_ = false;
};

CabReport makeFailure(CabStatus status, std::string detail, size_t offset) {
    CabReport report;
    report.status = status;
    report.detail = std::move(detail);
    report.errorOffset = offset;
    return report;
}

bool isAsciiAlpha(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

}  // namespace

uint32_t csum32(uint32_t seed, const uint8_t* data, size_t length) {
    uint32_t checksum = seed;
    size_t index = 0;
    for (; index + 4u <= length; index += 4u) {
        const uint32_t word =
            static_cast<uint32_t>(data[index]) |
            (static_cast<uint32_t>(data[index + 1u]) << 8) |
            (static_cast<uint32_t>(data[index + 2u]) << 16) |
            (static_cast<uint32_t>(data[index + 3u]) << 24);
        checksum ^= word;
    }

    // The 1..3 byte tail is treated as the most significant bytes of a word
    // (big-endian fragment), per the MS-CAB CSUM32 specification.
    uint32_t tail = 0;
    int shift = 24;
    while (index < length) {
        tail |= static_cast<uint32_t>(data[index])
                << static_cast<uint32_t>(shift);
        ++index;
        shift -= 8;
    }
    return checksum ^ tail;
}

uint32_t cfdataChecksum(uint16_t cbData, uint16_t cbUncomp,
                        const uint8_t* body) {
    uint8_t prefix[4];
    prefix[0] = static_cast<uint8_t>(cbData & 0xffu);
    prefix[1] = static_cast<uint8_t>((cbData >> 8) & 0xffu);
    prefix[2] = static_cast<uint8_t>(cbUncomp & 0xffu);
    prefix[3] = static_cast<uint8_t>((cbUncomp >> 8) & 0xffu);
    uint32_t checksum = csum32(0, prefix, sizeof(prefix));
    if (body != nullptr && cbData != 0u) {
        checksum = csum32(checksum, body, cbData);
    }
    return checksum;
}

const char* statusName(CabStatus status) {
    switch (status) {
        case CabStatus::Ok:
            return "Ok";
        case CabStatus::Truncated:
            return "Truncated";
        case CabStatus::BadSignature:
            return "BadSignature";
        case CabStatus::ReservedFieldNonZero:
            return "ReservedFieldNonZero";
        case CabStatus::SizeMismatch:
            return "SizeMismatch";
        case CabStatus::UnsupportedVersion:
            return "UnsupportedVersion";
        case CabStatus::EmptyStructure:
            return "EmptyStructure";
        case CabStatus::BadFlags:
            return "BadFlags";
        case CabStatus::MultiVolumeCabinet:
            return "MultiVolumeCabinet";
        case CabStatus::BadReserveField:
            return "BadReserveField";
        case CabStatus::FolderTableOutOfBounds:
            return "FolderTableOutOfBounds";
        case CabStatus::InvalidFolder:
            return "InvalidFolder";
        case CabStatus::FileTableOutOfBounds:
            return "FileTableOutOfBounds";
        case CabStatus::MetadataOverlap:
            return "MetadataOverlap";
        case CabStatus::BadCompressionType:
            return "BadCompressionType";
        case CabStatus::DataBlockOutOfBounds:
            return "DataBlockOutOfBounds";
        case CabStatus::DataBlockTooLarge:
            return "DataBlockTooLarge";
        case CabStatus::ChecksumMismatch:
            return "ChecksumMismatch";
        case CabStatus::DataRegionOverlap:
            return "DataRegionOverlap";
        case CabStatus::BombCompressionRatio:
            return "BombCompressionRatio";
        case CabStatus::BombCompressedSize:
            return "BombCompressedSize";
        case CabStatus::BombUncompressedSize:
            return "BombUncompressedSize";
        case CabStatus::FileFolderIndexOutOfRange:
            return "FileFolderIndexOutOfRange";
        case CabStatus::FileOffsetOverflow:
            return "FileOffsetOverflow";
        case CabStatus::FileRangeOutOfBounds:
            return "FileRangeOutOfBounds";
        case CabStatus::FileRangeOverlap:
            return "FileRangeOverlap";
        case CabStatus::IllegalPath:
            return "IllegalPath";
        case CabStatus::DuplicateFileName:
            return "DuplicateFileName";
    }
    return "Unknown";
}

// Rejects traversal, absolute/UNC paths, drive letters, NTFS alternate data
// streams and control characters. Internal subdirectory separators are allowed.
CabStatus validatePath(const std::string& name) {
    if (name.empty()) {
        return CabStatus::IllegalPath;
    }
    const char first = name.front();
    if (first == '\\' || first == '/') {
        return CabStatus::IllegalPath;
    }
    if (name.size() >= 2u && isAsciiAlpha(first) && name[1] == ':') {
        return CabStatus::IllegalPath;
    }

    enum class Part { Start, Segment, Dot };
    Part state = Part::Start;
    int dots = 0;
    for (char raw : name) {
        const unsigned char ch = static_cast<unsigned char>(raw);
        if (ch < 0x20u || ch == 0x7fu) {
            return CabStatus::IllegalPath;
        }
        if (ch == ':') {
            return CabStatus::IllegalPath;  // drive letter or NTFS ADS
        }
        if (ch == '\\' || ch == '/') {
            if (state == Part::Dot && dots == 2) {
                return CabStatus::IllegalPath;  // ".." segment
            }
            state = Part::Start;
            dots = 0;
            continue;
        }
        if (state == Part::Start) {
            if (ch == '.') {
                state = Part::Dot;
                dots = 1;
            } else {
                state = Part::Segment;
            }
        } else if (state == Part::Dot && ch == '.') {
            ++dots;
        } else if (state == Part::Dot) {
            state = Part::Segment;
        }
    }
    if (state == Part::Dot && dots == 2) {
        return CabStatus::IllegalPath;
    }
    return CabStatus::Ok;
}

std::string normalizeName(const std::string& name) {
    std::string normalized = name;
    for (char& ch : normalized) {
        if (ch == '/') {
            ch = '\\';
        }
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return normalized;
}

uint16_t baseCompressionType(uint16_t typeCompress) {
    return static_cast<uint16_t>(typeCompress & 0x0003u);
}

CabReport auditBuffer(const uint8_t* data, size_t size,
                      const CabAuditConfig& config) {
    if (data == nullptr || size < kHeaderSize) {
        return makeFailure(CabStatus::Truncated,
                           "buffer smaller than 36-byte CFHEADER", size);
    }

    Cursor cursor(data, size);
    const uint32_t signature = cursor.u32();
    if (signature != kSignature) {
        return makeFailure(CabStatus::BadSignature,
                           "missing \"MSCF\" signature", 0);
    }

    const uint32_t reserved1 = cursor.u32();
    const uint32_t cbCabinet = cursor.u32();
    const uint32_t reserved2 = cursor.u32();
    const uint32_t coffFiles = cursor.u32();
    const uint32_t reserved3 = cursor.u32();
    const uint8_t versionMinor = cursor.u8();
    const uint8_t versionMajor = cursor.u8();
    const uint16_t folderCount = cursor.u16();
    const uint16_t fileCount = cursor.u16();
    const uint16_t flags = cursor.u16();
    const uint16_t setId = cursor.u16();
    const uint16_t cabinetIndex = cursor.u16();
    (void)setId;
    (void)cabinetIndex;
    if (cursor.failed()) {
        return makeFailure(CabStatus::Truncated,
                           "CFHEADER fields exceed buffer",
                           cursor.position());
    }

    if (reserved1 != 0u || reserved2 != 0u || reserved3 != 0u) {
        return makeFailure(CabStatus::ReservedFieldNonZero,
                           "CFHEADER reserved DWORD is non-zero", 4);
    }
    if (static_cast<uint64_t>(cbCabinet) != size) {
        return makeFailure(
            CabStatus::SizeMismatch,
            "cbCabinet does not equal buffer length; trailing or leading "
            "polyglot bytes present",
            8);
    }
    if (versionMinor != 3u || versionMajor != 1u) {
        return makeFailure(CabStatus::UnsupportedVersion,
                           "only cabinet version 1.3 is supported", 24);
    }
    if (folderCount == 0u || fileCount == 0u) {
        return makeFailure(CabStatus::EmptyStructure,
                           "cFolders and cFiles must both be non-zero", 26);
    }
    if ((flags & static_cast<uint16_t>(~kKnownFlags)) != 0u) {
        return makeFailure(CabStatus::BadFlags,
                           "undefined CFHEADER flag bit set", 30);
    }

    const bool multiVolume =
        (flags & (flagPrevCabinet | flagNextCabinet)) != 0u;
    if (multiVolume && config.rejectMultiVolume) {
        return makeFailure(CabStatus::MultiVolumeCabinet,
                           "PREV_CABINET/NEXT_CABINET multi-volume cabinet is "
                           "not supported",
                           30);
    }

    uint16_t cbCFHeader = 0;
    uint16_t cbCFFolder = 0;
    uint16_t cbCFData = 0;
    if ((flags & flagReservePresent) != 0u) {
        cbCFHeader = cursor.u16();
        cbCFFolder = cursor.u16();
        cbCFData = cursor.u16();
        if (cursor.failed()) {
            return makeFailure(CabStatus::Truncated,
                               "reserve size triple exceeds buffer",
                               cursor.position());
        }
    }

    if ((flags & flagPrevCabinet) != 0u) {
        cursor.cString(size);
        cursor.cString(size);
        if (cursor.failed()) {
            return makeFailure(CabStatus::Truncated,
                               "previous cabinet strings exceed buffer",
                               cursor.position());
        }
    }
    if ((flags & flagNextCabinet) != 0u) {
        cursor.cString(size);
        cursor.cString(size);
        if (cursor.failed()) {
            return makeFailure(CabStatus::Truncated,
                               "next cabinet strings exceed buffer",
                               cursor.position());
        }
    }
    if (cbCFHeader != 0u) {
        cursor.skip(cbCFHeader);
        if (cursor.failed()) {
            return makeFailure(CabStatus::BadReserveField,
                               "header reserve area exceeds buffer",
                               cursor.position());
        }
    }

    const size_t headerEnd = cursor.position();

    const uint64_t folderTableSize =
        static_cast<uint64_t>(folderCount) *
        (static_cast<uint64_t>(kFolderSize) + cbCFFolder);
    const uint64_t folderTableEnd =
        static_cast<uint64_t>(headerEnd) + folderTableSize;
    if (folderTableEnd > size) {
        return makeFailure(CabStatus::FolderTableOutOfBounds,
                           "CFFOLDER table extends past cbCabinet",
                           headerEnd);
    }

    CabReport report;
    report.folderCount = folderCount;
    report.fileCount = fileCount;
    report.multiVolume = multiVolume;
    report.headerSize = headerEnd;

    const HalfOpenRange folderTableRange{
        static_cast<uint64_t>(headerEnd), folderTableEnd};
    const HalfOpenRange fileTableRange{static_cast<uint64_t>(coffFiles),
                                       static_cast<uint64_t>(size)};
    if (overlaps(folderTableRange, fileTableRange)) {
        return makeFailure(CabStatus::MetadataOverlap,
                           "CFFILE table overlaps CFFOLDER table",
                           static_cast<size_t>(coffFiles));
    }

    for (uint16_t index = 0; index < folderCount; ++index) {
        const size_t entryOffset = cursor.position();
        CabFolderInfo folder;
        folder.coffCabStart = cursor.u32();
        folder.dataBlockCount = cursor.u16();
        const uint16_t rawType = cursor.u16();
        folder.typeCompressRaw = rawType;
        folder.typeCompress = baseCompressionType(rawType);
        if (cursor.failed()) {
            return makeFailure(CabStatus::FolderTableOutOfBounds,
                               "CFFOLDER entry extends past table",
                               entryOffset);
        }
        if (folder.dataBlockCount == 0u) {
            return makeFailure(CabStatus::InvalidFolder,
                               "CFFOLDER declares zero CFDATA blocks",
                               entryOffset);
        }

        // None and MSZIP store no per-folder level/window bits; Quantum/LZX
        // encode them in the upper tcomp bits.
        const uint16_t upperBits =
            static_cast<uint16_t>(rawType & 0xfffcu);
        if ((folder.typeCompress == 0u || folder.typeCompress == 1u) &&
            upperBits != 0u) {
            return makeFailure(CabStatus::BadCompressionType,
                               "unknown compression type in CFFOLDER",
                               entryOffset + 6u);
        }
        if (folder.typeCompress == 2u) {
            // Quantum: level 1..7 in bits 8..10.
            const uint16_t level =
                static_cast<uint16_t>((rawType >> 8) & 0x0007u);
            if (level < 1u || level > 7u ||
                (rawType & 0x00fcu) != 0u ||
                (rawType & 0xf800u) != 0u) {
                return makeFailure(CabStatus::BadCompressionType,
                                   "invalid Quantum compression level",
                                   entryOffset + 6u);
            }
        }
        if (folder.typeCompress == 3u) {
            // LZX: window order 15..21 in bits 8..12.
            const uint16_t window =
                static_cast<uint16_t>((rawType >> 8) & 0x001fu);
            if (window < 15u || window > 21u ||
                (rawType & 0x0004u) != 0u ||
                (rawType & 0xe000u) != 0u) {
                return makeFailure(CabStatus::BadCompressionType,
                                   "invalid LZX window size",
                                   entryOffset + 6u);
            }
        }
        if (folder.typeCompress > 3u) {
            return makeFailure(CabStatus::BadCompressionType,
                               "compression type outside None/MSZIP/Quantum/LZX",
                               entryOffset + 6u);
        }

        if (cbCFFolder != 0u) {
            cursor.skip(cbCFFolder);
            if (cursor.failed()) {
                return makeFailure(CabStatus::BadReserveField,
                                   "folder reserve area exceeds table",
                                   entryOffset);
            }
        }
        report.folders.push_back(folder);
    }

    if (static_cast<uint64_t>(coffFiles) < folderTableEnd ||
        static_cast<uint64_t>(coffFiles) > size) {
        return makeFailure(CabStatus::MetadataOverlap,
                           "coffFiles must follow the CFFOLDER table",
                           static_cast<size_t>(coffFiles));
    }

    // CFFILE table: walk from coffFiles while honoring every declared entry and
    // its NUL-terminated name.
    Cursor fileCursor(data, size);
    fileCursor.skip(coffFiles);
    if (fileCursor.failed()) {
        return makeFailure(CabStatus::FileTableOutOfBounds,
                           "coffFiles points past cbCabinet",
                           static_cast<size_t>(coffFiles));
    }
    for (uint16_t index = 0; index < fileCount; ++index) {
        const size_t entryOffset = fileCursor.position();
        CabFileInfo file;
        file.cbFile = fileCursor.u32();
        file.uoffFolderStart = fileCursor.u32();
        file.iFolder = fileCursor.u16();
        fileCursor.u16();  // date
        fileCursor.u16();  // time
        file.attribs = fileCursor.u16();
        if (fileCursor.failed()) {
            return makeFailure(CabStatus::FileTableOutOfBounds,
                               "CFFILE fixed fields extend past cbCabinet",
                               entryOffset);
        }
        file.name = fileCursor.cString(size);
        if (fileCursor.failed()) {
            return makeFailure(CabStatus::FileTableOutOfBounds,
                               "CFFILE szName is not NUL terminated in table",
                               entryOffset);
        }
        if (file.iFolder >= folderCount) {
            return makeFailure(CabStatus::FileFolderIndexOutOfRange,
                               "CFFILE.iFolder is not a valid folder",
                               entryOffset + 8u);
        }
        const CabStatus pathStatus = validatePath(file.name);
        if (pathStatus != CabStatus::Ok) {
            return makeFailure(pathStatus,
                               "rejected CFFILE path: " + file.name,
                               entryOffset);
        }
        report.files.push_back(file);
    }
    const size_t metadataEnd = fileCursor.position();
    report.metadataSize = metadataEnd;

    const HalfOpenRange headerRange{0, static_cast<uint64_t>(metadataEnd)};

    std::vector<HalfOpenRange> dataRanges;
    dataRanges.reserve(static_cast<size_t>(folderCount) * 2u);

    for (uint16_t folderIndex = 0; folderIndex < folderCount; ++folderIndex) {
        CabFolderInfo& folder = report.folders[folderIndex];
        uint64_t blockOffset = folder.coffCabStart;

        for (uint16_t blockIndex = 0; blockIndex < folder.dataBlockCount;
             ++blockIndex) {
            if (blockOffset + kDataHeaderSize > size) {
                return makeFailure(CabStatus::DataBlockOutOfBounds,
                                   "CFDATA header extends past cbCabinet",
                                   static_cast<size_t>(blockOffset));
            }
            const size_t entryOffset = static_cast<size_t>(blockOffset);
            const uint32_t csum =
                static_cast<uint32_t>(data[entryOffset]) |
                (static_cast<uint32_t>(data[entryOffset + 1u]) << 8) |
                (static_cast<uint32_t>(data[entryOffset + 2u]) << 16) |
                (static_cast<uint32_t>(data[entryOffset + 3u]) << 24);
            const uint16_t cbData =
                static_cast<uint16_t>(
                    static_cast<uint16_t>(data[entryOffset + 4u]) |
                    static_cast<uint16_t>(
                        static_cast<uint16_t>(data[entryOffset + 5u]) << 8));
            const uint16_t cbUncomp =
                static_cast<uint16_t>(
                    static_cast<uint16_t>(data[entryOffset + 6u]) |
                    static_cast<uint16_t>(
                        static_cast<uint16_t>(data[entryOffset + 7u]) << 8));

            if (cbData > kMaxCbData) {
                return makeFailure(CabStatus::DataBlockTooLarge,
                                   "CFDATA.cbData exceeds 38912 bytes",
                                   entryOffset + 4u);
            }
            if (cbUncomp > kMaxCbUncomp) {
                return makeFailure(CabStatus::DataBlockTooLarge,
                                   "CFDATA.cbUncomp exceeds 32768 bytes",
                                   entryOffset + 6u);
            }
            const uint64_t blockEnd =
                blockOffset + kDataHeaderSize +
                static_cast<uint64_t>(cbData) + cbCFData;
            if (blockEnd > size) {
                return makeFailure(CabStatus::DataBlockOutOfBounds,
                                   "CFDATA body extends past cbCabinet",
                                   entryOffset);
            }

            const uint8_t* body = data + entryOffset + kDataHeaderSize;
            if (csum != 0u) {
                const uint32_t actual =
                    cfdataChecksum(cbData, cbUncomp, body);
                if (actual != csum) {
                    return makeFailure(
                        CabStatus::ChecksumMismatch,
                        "CFDATA CSUM32 checksum is forged or corrupted",
                        entryOffset);
                }
            }

            const HalfOpenRange blockRange{
                blockOffset,
                blockEnd};
            if (overlaps(blockRange, headerRange)) {
                return makeFailure(CabStatus::DataRegionOverlap,
                                   "CFDATA covers header/folder/file metadata",
                                   entryOffset);
            }
            for (const HalfOpenRange& existing : dataRanges) {
                if (overlaps(existing, blockRange)) {
                    return makeFailure(
                        CabStatus::DataRegionOverlap,
                        "CFDATA physical intervals overlap across folders",
                        entryOffset);
                }
            }
            dataRanges.push_back(blockRange);

            folder.totalCompressedBytes += cbData;
            folder.totalUncompressedBytes += cbUncomp;
            report.totalCompressedBytes += cbData;
            report.totalUncompressedBytes += cbUncomp;

            blockOffset = blockEnd;
        }

        if (folder.totalCompressedBytes > config.maxCompressedBytes) {
            return makeFailure(CabStatus::BombCompressedSize,
                               "aggregate CFDATA payload exceeds limit",
                               static_cast<size_t>(folder.coffCabStart));
        }
        if (folder.totalUncompressedBytes > config.maxUncompressedBytes) {
            return makeFailure(CabStatus::BombUncompressedSize,
                               "aggregate decompressed output exceeds limit",
                               static_cast<size_t>(folder.coffCabStart));
        }
        if (folder.totalCompressedBytes != 0u) {
            folder.compressionRatio =
                static_cast<double>(folder.totalUncompressedBytes) /
                static_cast<double>(folder.totalCompressedBytes);
            if (folder.compressionRatio > config.maxCompressionRatio) {
                return makeFailure(
                    CabStatus::BombCompressionRatio,
                    "folder decompression ratio exceeds configured limit",
                    static_cast<size_t>(folder.coffCabStart));
            }
        }
    }

    if (report.totalCompressedBytes > config.maxCompressedBytes) {
        return makeFailure(CabStatus::BombCompressedSize,
                           "total CFDATA payload exceeds limit", 0);
    }
    if (report.totalUncompressedBytes > config.maxUncompressedBytes) {
        return makeFailure(CabStatus::BombUncompressedSize,
                           "total decompressed output exceeds limit", 0);
    }
    if (report.totalCompressedBytes != 0u) {
        report.compressionRatio =
            static_cast<double>(report.totalUncompressedBytes) /
            static_cast<double>(report.totalCompressedBytes);
    }

    // Logical CFFILE interval validation and case-insensitive name audit.
    std::vector<std::vector<HalfOpenRange>> logicalRanges(folderCount);
    std::unordered_set<std::string> seenNames;
    seenNames.reserve(static_cast<size_t>(fileCount) * 2u);

    for (const CabFileInfo& file : report.files) {
        const CabFolderInfo& folder = report.folders[file.iFolder];
        const uint64_t start = file.uoffFolderStart;
        const uint64_t end = start + static_cast<uint64_t>(file.cbFile);
        if (end > static_cast<uint64_t>(
                      std::numeric_limits<uint32_t>::max())) {
            return makeFailure(
                CabStatus::FileOffsetOverflow,
                "uoffFolderStart + cbFile wraps the 32-bit logical space",
                0);
        }
        if (end > folder.totalUncompressedBytes) {
            return makeFailure(
                CabStatus::FileRangeOutOfBounds,
                "CFFILE logical range exceeds folder uncompressed output",
                0);
        }

        const HalfOpenRange logical{start, end};
        for (const HalfOpenRange& existing : logicalRanges[file.iFolder]) {
            if (overlaps(existing, logical)) {
                return makeFailure(
                    CabStatus::FileRangeOverlap,
                    "CFFILE logical ranges overlap within the same folder",
                    0);
            }
        }
        logicalRanges[file.iFolder].push_back(logical);

        const std::string normalized = normalizeName(file.name);
        if (!seenNames.insert(normalized).second) {
            return makeFailure(
                CabStatus::DuplicateFileName,
                "case-insensitive duplicate CFFILE name: " + file.name, 0);
        }
    }

    report.status = CabStatus::Ok;
    return report;
}

CabReport auditBuffer(const std::vector<uint8_t>& data,
                      const CabAuditConfig& config) {
    return auditBuffer(data.empty() ? nullptr : data.data(), data.size(),
                       config);
}

}  // namespace cabaudit
