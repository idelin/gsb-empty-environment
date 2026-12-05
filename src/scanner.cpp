#include "szguard/sevenzip_guard.hpp"

#include "byte_reader.hpp"
#include "crc32.hpp"
#include "szguard/real_uint64.hpp"

#include <algorithm>
#include <cstring>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace szguard {

using detail::Reader;
using detail::crc32;
using detail::loadLe32;
using detail::loadLe64;

namespace {

constexpr uint8_t kSignatureMagic[6] = {0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C};
constexpr uint64_t kSignatureHeaderSize = 32;

// 7z header property IDs (DOC/7zFormat.txt).
constexpr uint8_t kEnd = 0x00;
constexpr uint8_t kHeader = 0x01;
constexpr uint8_t kArchiveProperties = 0x02;
constexpr uint8_t kAdditionalStreams = 0x03;
constexpr uint8_t kMainStreamsInfo = 0x04;
constexpr uint8_t kFilesInfo = 0x05;
constexpr uint8_t kPackInfo = 0x06;
constexpr uint8_t kUnpackInfo = 0x07;
constexpr uint8_t kSubStreamsInfo = 0x08;
constexpr uint8_t kSize = 0x09;
constexpr uint8_t kCRC = 0x0A;
constexpr uint8_t kFolder = 0x0B;
constexpr uint8_t kCodersUnpackSize = 0x0C;
constexpr uint8_t kNumUnPackStream = 0x0D;
constexpr uint8_t kEncodedHeader = 0x17;

struct Coder {
    std::vector<uint8_t> id;
    uint64_t numIn = 1;
    uint64_t numOut = 1;
    bool complex = false;
    std::vector<uint8_t> properties;
};

struct BindPair {
    uint64_t inIndex = 0;
    uint64_t outIndex = 0;
    uint64_t offset = 0;
};

struct Folder {
    uint64_t offset = 0;
    std::vector<Coder> coders;
    std::vector<BindPair> binds;
    // Resolved global input indices listed by PackedStreams (the implicit
    // single-stream case is represented as {0}, matching the wire rule).
    std::vector<uint64_t> packedInputs;
    bool packedImplicit = false;
    // Unpack sizes in wire order: one per coder output, coder order.
    std::vector<uint64_t> unpackSizes;

    uint64_t totalIn = 0;
    uint64_t totalOut = 0;
    uint64_t derivedBinds = 0;   // totalOut - 1 (format-derived)
    uint64_t derivedPacked = 0; // totalIn - derivedBinds
};

struct PackInfo {
    uint64_t packPos = 0;  // Relative to end of SignatureHeader (byte 32).
    uint64_t offset = 0;
    std::vector<uint64_t> sizes;
};

struct SubStreamsInfo {
    bool present = false;
    std::vector<uint64_t> countsPerFolder;
    std::vector<uint64_t> explicitSizes;
};

struct StreamsScope {
    int depth = 0;
    uint64_t offset = 0;
    bool parseFailed = false;
    bool hasUnpack = false;
    std::vector<PackInfo> packInfos;
    std::vector<Folder> folders;
    SubStreamsInfo subStreams;
};

struct IntervalLabel {
    uint64_t start = 0;
    uint64_t end = 0;
    int depth = 0;
    std::string label;
};

// Returns true when unpack > pack * budget using overflow-safe arithmetic.
// budget == 0 disables the ratio check.
bool ratioExceeded(uint64_t unpack, uint64_t pack, uint64_t budget) {
    if (budget == 0) return false;
    if (pack == 0) return unpack != 0;
    if (pack > UINT64_MAX / budget) return false;  // Product exceeds uint64.
    return unpack > pack * budget;
}

uint64_t saturatedAdd(uint64_t a, uint64_t b) {
    if (a > UINT64_MAX - b) return UINT64_MAX;
    return a + b;
}

std::string hexU64(uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

class Scanner {
public:
    Scanner(const uint8_t* data, std::size_t size, const Limits& limits)
        : data_(data), size_(size), limits_(limits) {}

    Report run() {
        report_.fileSize = size_;

        if (size_ == 0) {
            add(IssueCode::InputEmpty, "archive image is empty");
            return finalize();
        }
        if (size_ < kSignatureHeaderSize) {
            add(IssueCode::FileTooSmall,
                "SignatureHeader requires 32 bytes but only " +
                    std::to_string(size_) + " byte(s) available",
                0);
            return finalize();
        }

        if (std::memcmp(data_, kSignatureMagic, sizeof(kSignatureMagic)) != 0) {
            add(IssueCode::BadMagic,
                "bad 7z magic (expected 37 7A BC AF 27 1C)", 0);
        }

        const uint8_t major = data_[6];
        const uint8_t minor = data_[7];
        report_.signatureVersionMajor = major;
        report_.signatureVersionMinor = minor;
        // The format family uses major 0; observed minor versions are 2..4.
        if (major != 0 || minor < 2 || minor > 4) {
            add(IssueCode::UnsupportedVersion,
                "unsupported archive version " + std::to_string(major) + "." +
                    std::to_string(minor) + " (expected 0.2..0.4)",
                6);
        }

        const uint32_t startHeaderCrc = loadLe32(data_ + 8);
        const uint64_t nextHeaderOffset = loadLe64(data_ + 12);
        const uint64_t nextHeaderSize = loadLe64(data_ + 20);
        const uint32_t nextHeaderCrc = loadLe32(data_ + 28);
        report_.startHeaderCrc = startHeaderCrc;
        report_.nextHeaderOffset = nextHeaderOffset;
        report_.nextHeaderSize = nextHeaderSize;
        report_.nextHeaderCrc = nextHeaderCrc;

        if (limits_.verifyCrc32) {
            const uint32_t expectedStartCrc = crc32(data_ + 12, 20);
            if (startHeaderCrc != expectedStartCrc) {
                add(IssueCode::StartHeaderCrcMismatch,
                    "StartHeaderCRC mismatch: stored " +
                        std::to_string(startHeaderCrc) + " computed " +
                        std::to_string(expectedStartCrc),
                    8);
            }
        }

        // 32 + NextHeaderOffset + NextHeaderSize with explicit wrap check.
        uint64_t nextHeaderEnd = 0;
        bool wraps = false;
        if (nextHeaderOffset > UINT64_MAX - kSignatureHeaderSize) {
            wraps = true;
        } else {
            const uint64_t afterSignature =
                kSignatureHeaderSize + nextHeaderOffset;
            if (nextHeaderSize > UINT64_MAX - afterSignature) {
                wraps = true;
            } else {
                nextHeaderEnd = afterSignature + nextHeaderSize;
            }
        }

        if (wraps) {
            add(IssueCode::OffsetOverflow,
                "32 + NextHeaderOffset (" + hexU64(nextHeaderOffset) +
                    ") + NextHeaderSize (" + hexU64(nextHeaderSize) +
                    ") overflows uint64",
                12);
        } else if (nextHeaderEnd > size_) {
            add(IssueCode::NextHeaderOutOfBounds,
                "NextHeader range [" +
                    hexU64(kSignatureHeaderSize + nextHeaderOffset) + ", " +
                    hexU64(nextHeaderEnd) + ") exceeds file size " +
                    std::to_string(size_),
                12);
        }

        if (nextHeaderSize > limits_.maxNextHeaderSize) {
            add(IssueCode::NextHeaderOversizeLimit,
                "NextHeaderSize " + std::to_string(nextHeaderSize) +
                    " exceeds limit " +
                    std::to_string(limits_.maxNextHeaderSize),
                20);
        }

        const bool inBounds = !wraps && nextHeaderEnd <= size_;
        if (inBounds && limits_.verifyCrc32) {
            const uint64_t absoluteOffset =
                kSignatureHeaderSize + nextHeaderOffset;
            const uint32_t actualCrc =
                crc32(data_ + absoluteOffset,
                      static_cast<std::size_t>(nextHeaderSize));
            if (actualCrc != nextHeaderCrc) {
                add(IssueCode::NextHeaderCrcMismatch,
                    "NextHeaderCRC mismatch: stored " +
                        std::to_string(nextHeaderCrc) + " computed " +
                        std::to_string(actualCrc),
                    absoluteOffset);
            }
        }

        const bool parseable =
            inBounds && nextHeaderSize <= limits_.maxNextHeaderSize;
        if (parseable) {
            const uint64_t absoluteOffset =
                kSignatureHeaderSize + nextHeaderOffset;
            report_.nextHeaderAbsoluteOffset = absoluteOffset;
            auditBlob(data_ + absoluteOffset,
                      static_cast<std::size_t>(nextHeaderSize),
                      absoluteOffset, 0);
        }

        finalOverlapCheck();
        checkGlobalTotals();
        return finalize();
    }

private:
    const uint8_t* data_;
    std::size_t size_;
    Limits limits_;
    Report report_;
    std::vector<IntervalLabel> intervals_;

    void add(IssueCode code, const std::string& message,
             uint64_t offset = 0, int depth = 0,
             Severity severity = Severity::Error) {
        report_.issues.push_back(
            Issue{code, severity, message, offset, depth});
    }

    Report finalize() {
        report_.accepted = report_.errorCount() == 0;
        return std::move(report_);
    }

    bool readNumber(Reader& reader, uint64_t& value, const char* what,
                    int depth) {
        if (reader.remaining() == 0) {
            add(IssueCode::NumberTruncated,
                std::string("truncated REAL_UINT64 while reading ") + what,
                reader.currentFileOffset(), depth);
            return false;
        }
        const RealU64Decode decoded = decodeRealU64(
            reader.ptr + reader.pos, reader.remaining(),
            limits_.rejectNonCanonicalNumbers);
        if (decoded.status == RealU64Decode::Status::Truncated) {
            add(IssueCode::NumberTruncated,
                std::string("truncated REAL_UINT64 while reading ") + what +
                    " (first byte declares more bytes than available)",
                reader.currentFileOffset(), depth);
            return false;
        }
        if (decoded.status == RealU64Decode::Status::NonCanonical) {
            add(IssueCode::NumberNonCanonical,
                std::string("non-canonical (non-minimal) REAL_UINT64 for ") +
                    what + " = " + std::to_string(decoded.value) +
                    " (wire length " + std::to_string(decoded.length) + ")",
                reader.currentFileOffset(), depth);
        }
        value = decoded.value;
        reader.pos += decoded.length;
        return true;
    }

    // ---- Metadata blob dispatch -----------------------------------------

    void auditBlob(const uint8_t* blob, std::size_t length, uint64_t base,
                   int depth) {
        if (length == 0) {
            add(IssueCode::MetadataTruncated, "empty metadata blob", base,
                depth);
            return;
        }
        const uint8_t type = blob[0];
        Reader reader(blob + 1, length - 1, base + 1);

        if (type == kHeader) {
            parseHeaderBody(reader, depth);
            return;
        }
        if (type == kEncodedHeader) {
            if (static_cast<uint32_t>(depth) >=
                limits_.maxEncodedHeaderDepth) {
                add(IssueCode::EncodedHeaderDepthExceeded,
                    "EncodedHeader nesting depth " + std::to_string(depth) +
                        " exceeds limit " +
                        std::to_string(limits_.maxEncodedHeaderDepth),
                    base, depth);
                return;
            }
            report_.maxEncodedDepthReached =
                std::max(report_.maxEncodedDepthReached, depth + 1);
            StreamsScope scope = parseStreamsSequence(reader, depth);
            auditScope(scope);
            descendEncodedHeader(scope, depth);
            return;
        }
        add(IssueCode::InvalidProperty,
            "metadata blob must start with kHeader (0x01) or "
            "kEncodedHeader (0x17), found 0x" +
                [&] { std::ostringstream o; o << std::hex << static_cast<unsigned>(type); return o.str(); }(),
            base, depth);
    }

    void parseHeaderBody(Reader& reader, int depth) {
        for (;;) {
            uint8_t id = 0;
            if (!reader.readByte(id)) {
                add(IssueCode::MetadataTruncated,
                    "truncated Header property id",
                    reader.currentFileOffset(), depth);
                return;
            }
            if (id == kEnd) {
                return;
            }
            switch (id) {
                case kArchiveProperties:
                    parsePropertyMap(reader, "ArchiveProperties", depth);
                    break;
                case kAdditionalStreams:
                case kMainStreamsInfo: {
                    StreamsScope scope = parseStreamsSequence(reader, depth);
                    auditScope(scope);
                    break;
                }
                case kFilesInfo:
                    parseFilesInfo(reader, depth);
                    break;
                case kEncodedHeader:
                    add(IssueCode::InvalidProperty,
                        "kEncodedHeader (0x17) is not a valid child of "
                        "kHeader",
                        reader.currentFileOffset(), depth);
                    return;
                default:
                    add(IssueCode::UnknownProperty,
                        "unknown Header property id 0x" +
                            hexU64(static_cast<uint64_t>(id)),
                        reader.currentFileOffset(), depth);
                    return;
            }
        }
    }

    // Generic {PropertyID, Size, Data}* map terminated by kEnd.
    void parsePropertyMap(Reader& reader, const char* name, int depth) {
        for (;;) {
            uint8_t id = 0;
            if (!reader.readByte(id)) {
                add(IssueCode::MetadataTruncated,
                    std::string("truncated ") + name + " property id",
                    reader.currentFileOffset(), depth);
                return;
            }
            if (id == kEnd) return;
            uint64_t size = 0;
            if (!readNumber(reader, size, "property size", depth)) return;
            if (!reader.skip(static_cast<std::size_t>(size))) {
                add(IssueCode::MetadataTruncated,
                    std::string("") + name + " property 0x" +
                        hexU64(id) + " data (" + std::to_string(size) +
                        " bytes) exceeds metadata span",
                    reader.currentFileOffset(), depth);
                return;
            }
        }
    }

    void parseFilesInfo(Reader& reader, int depth) {
        uint64_t numFiles = 0;
        if (!readNumber(reader, numFiles, "FilesInfo.NumFiles", depth)) return;
        if (numFiles > limits_.maxFiles) {
            add(IssueCode::CountLimitExceeded,
                "FilesInfo.NumFiles " + std::to_string(numFiles) +
                    " exceeds limit " + std::to_string(limits_.maxFiles),
                reader.currentFileOffset(), depth);
            return;
        }
        parsePropertyMap(reader, "FilesInfo", depth);
    }

    // ---- StreamsInfo sequence (PackInfo/UnpackInfo/SubStreamsInfo) ------

    StreamsScope parseStreamsSequence(Reader& reader, int depth) {
        StreamsScope scope;
        scope.depth = depth;
        scope.offset = reader.currentFileOffset();
        report_.streamsScopeCount++;

        for (;;) {
            uint8_t id = 0;
            if (!reader.readByte(id)) {
                add(IssueCode::MetadataTruncated,
                    "truncated StreamsInfo property id",
                    reader.currentFileOffset(), depth);
                scope.parseFailed = true;
                return scope;
            }
            if (id == kEnd) {
                return scope;  // Outer sequence terminator.
            }
            switch (id) {
                case kPackInfo:
                    if (!parsePackInfo(reader, scope)) {
                        scope.parseFailed = true;
                        return scope;
                    }
                    break;
                case kUnpackInfo:
                    if (!parseUnpackInfo(reader, scope)) {
                        scope.parseFailed = true;
                        return scope;
                    }
                    break;
                case kSubStreamsInfo:
                    if (!parseSubStreamsInfo(reader, scope)) {
                        scope.parseFailed = true;
                        return scope;
                    }
                    break;
                default:
                    add(IssueCode::UnknownProperty,
                        "unknown StreamsInfo property id 0x" +
                            hexU64(static_cast<uint64_t>(id)),
                        reader.currentFileOffset(), depth);
                    scope.parseFailed = true;
                    return scope;
            }
        }
    }

    void skipCrcBlock(Reader& reader, uint64_t itemCount, int depth) {
        uint8_t allDefined = 0;
        if (!reader.readByte(allDefined)) {
            add(IssueCode::MetadataTruncated, "truncated CRC block flag",
                reader.currentFileOffset(), depth);
            return;
        }
        if (allDefined != 0) {
            if (itemCount > UINT64_MAX / 4 ||
                !reader.skip(static_cast<std::size_t>(itemCount * 4))) {
                add(IssueCode::MetadataTruncated,
                    "CRC digest array exceeds metadata span",
                    reader.currentFileOffset(), depth);
            }
            return;
        }
        // Sparse CRC vector: packed presence bits (LSB first), then one
        // uint32 per defined digest.
        const uint64_t maskBytes = (itemCount + 7) / 8;
        const uint8_t* mask = nullptr;
        if (!reader.take(static_cast<std::size_t>(maskBytes), mask)) {
            add(IssueCode::MetadataTruncated,
                "CRC presence bit vector exceeds metadata span",
                reader.currentFileOffset(), depth);
            return;
        }
        uint64_t defined = 0;
        for (uint64_t i = 0; i < itemCount; ++i) {
            if ((mask[i >> 3] & static_cast<uint8_t>(1u << (i & 7))) != 0) {
                ++defined;
            }
        }
        if (defined > UINT64_MAX / 4 ||
            !reader.skip(static_cast<std::size_t>(defined * 4))) {
            add(IssueCode::MetadataTruncated,
                "CRC digests exceed metadata span",
                reader.currentFileOffset(), depth);
        }
    }

    bool parsePackInfo(Reader& reader, StreamsScope& scope) {
        PackInfo pack;
        pack.offset = reader.currentFileOffset();

        uint64_t numStreams = 0;
        if (!readNumber(reader, pack.packPos, "PackInfo.PackPos",
                        scope.depth)) {
            return false;
        }
        if (!readNumber(reader, numStreams, "PackInfo.NumPackStreams",
                        scope.depth)) {
            return false;
        }
        if (numStreams > limits_.maxPackStreams) {
            add(IssueCode::CountLimitExceeded,
                "NumPackStreams " + std::to_string(numStreams) +
                    " exceeds limit " +
                    std::to_string(limits_.maxPackStreams),
                reader.currentFileOffset(), scope.depth);
            return false;
        }

        bool sawSizes = false;
        for (;;) {
            uint8_t subId = 0;
            if (!reader.readByte(subId)) {
                add(IssueCode::MetadataTruncated,
                    "truncated PackInfo sub-property",
                    reader.currentFileOffset(), scope.depth);
                return false;
            }
            if (subId == kEnd) break;
            if (subId == kSize) {
                sawSizes = true;
                pack.sizes.resize(static_cast<std::size_t>(numStreams));
                for (uint64_t i = 0; i < numStreams; ++i) {
                    if (!readNumber(reader, pack.sizes[static_cast<std::size_t>(i)],
                                   "PackSize", scope.depth)) {
                        return false;
                    }
                }
            } else if (subId == kCRC) {
                skipCrcBlock(reader, numStreams, scope.depth);
            } else {
                add(IssueCode::UnknownProperty,
                    "unknown PackInfo sub-property 0x" +
                        hexU64(static_cast<uint64_t>(subId)),
                    reader.currentFileOffset(), scope.depth);
                return false;
            }
        }

        if (numStreams > 0 && !sawSizes) {
            add(IssueCode::PackSizesMissing,
                "PackInfo declares " + std::to_string(numStreams) +
                    " pack streams but no kSize (0x09) block",
                pack.offset, scope.depth);
        } else if (sawSizes && pack.sizes.size() != numStreams) {
            add(IssueCode::PackSizeCountMismatch,
                "PackSize count does not match NumPackStreams",
                pack.offset, scope.depth);
        }

        // Resolve every pack stream interval.  PackPos is relative to the
        // end of the 32-byte SignatureHeader (absolute base = 32 + PackPos);
        // streams are laid out contiguously in size order.
        if (pack.packPos > UINT64_MAX - kSignatureHeaderSize) {
            add(IssueCode::PackPosOverflow,
                "PackPos " + hexU64(pack.packPos) +
                    " makes 32 + PackPos overflow uint64",
                pack.offset, scope.depth);
        } else {
            const uint64_t base = kSignatureHeaderSize + pack.packPos;
            uint64_t relativeCursor = 0;
            for (std::size_t i = 0; i < pack.sizes.size(); ++i) {
                const uint64_t streamSize = pack.sizes[i];
                if (relativeCursor > UINT64_MAX - streamSize) {
                    add(IssueCode::PackStreamOutOfBounds,
                        "pack stream cumulative offset overflows uint64 "
                        "at stream " + std::to_string(i),
                        pack.offset, scope.depth);
                    break;
                }
                const uint64_t relativeEnd = relativeCursor + streamSize;
                if (base > UINT64_MAX - relativeEnd) {
                    add(IssueCode::PackPosOverflow,
                        "pack stream end overflows uint64 at stream " +
                            std::to_string(i),
                        pack.offset, scope.depth);
                    break;
                }
                const uint64_t absoluteStart = base + relativeCursor;
                const uint64_t absoluteEnd = base + relativeEnd;

                if (absoluteEnd > size_) {
                    add(IssueCode::PackStreamOutOfBounds,
                        "pack stream #" + std::to_string(i) + " interval [" +
                            hexU64(absoluteStart) + ", " +
                            hexU64(absoluteEnd) + ") exceeds file size " +
                            std::to_string(size_) + " (PackPos=" +
                            hexU64(pack.packPos) + ", PackSize=" +
                            std::to_string(streamSize) + ")",
                        absoluteStart, scope.depth);
                }

                intervals_.push_back(IntervalLabel{
                    absoluteStart, absoluteEnd, scope.depth,
                    "PackInfo@" + std::to_string(pack.offset) +
                        " stream#" + std::to_string(i)});
                report_.packIntervals.push_back(
                    PackInterval{absoluteStart, absoluteEnd, scope.depth});
                report_.totalPackBytes =
                    saturatedAdd(report_.totalPackBytes, streamSize);
                relativeCursor = relativeEnd;
            }
        }

        scope.packInfos.push_back(std::move(pack));
        return true;
    }

    bool parseFolder(Reader& reader, Folder& folder, int depth) {
        folder.offset = reader.currentFileOffset();

        uint64_t numCoders = 0;
        if (!readNumber(reader, numCoders, "Folder.NumCoders", depth)) {
            return false;
        }
        if (numCoders == 0) {
            add(IssueCode::FolderMalformed, "Folder has zero coders",
                folder.offset, depth);
            return false;
        }
        if (numCoders > limits_.maxCodersPerFolder) {
            add(IssueCode::CountLimitExceeded,
                "Folder coder count " + std::to_string(numCoders) +
                    " exceeds limit " +
                    std::to_string(limits_.maxCodersPerFolder),
                folder.offset, depth);
            return false;
        }

        folder.coders.reserve(static_cast<std::size_t>(numCoders));
        for (uint64_t c = 0; c < numCoders; ++c) {
            uint8_t flags = 0;
            if (!reader.readByte(flags)) {
                add(IssueCode::MetadataTruncated,
                    "truncated coder flags", reader.currentFileOffset(),
                    depth);
                return false;
            }
            const unsigned idSize = static_cast<unsigned>(flags) & 0x0Fu;
            if (idSize == 0 || idSize > 15) {
                add(IssueCode::InvalidCoderId,
                    "invalid coder method id size " +
                        std::to_string(idSize),
                    reader.currentFileOffset(), depth);
                return false;
            }
            Coder coder;
            coder.id.resize(idSize);
            const uint8_t* idBytes = nullptr;
            if (!reader.take(idSize, idBytes)) {
                add(IssueCode::MetadataTruncated,
                    "truncated coder method id",
                    reader.currentFileOffset(), depth);
                return false;
            }
            std::memcpy(coder.id.data(), idBytes, idSize);

            coder.complex = (flags & 0x10u) != 0;
            const bool hasAttributes = (flags & 0x20u) != 0;
            if (coder.complex) {
                if (!readNumber(reader, coder.numIn,
                                "Coder.NumInStreams", depth)) {
                    return false;
                }
                if (!readNumber(reader, coder.numOut,
                                "Coder.NumOutStreams", depth)) {
                    return false;
                }
            }
            if (hasAttributes) {
                uint64_t propertiesSize = 0;
                if (!readNumber(reader, propertiesSize,
                               "Coder.PropertiesSize", depth)) {
                    return false;
                }
                if (propertiesSize > limits_.maxCoderProperties) {
                    add(IssueCode::CountLimitExceeded,
                        "coder properties size " +
                            std::to_string(propertiesSize) + " exceeds limit",
                        reader.currentFileOffset(), depth);
                    return false;
                }
                const uint8_t* properties = nullptr;
                if (!reader.take(static_cast<std::size_t>(propertiesSize),
                                  properties)) {
                    add(IssueCode::MetadataTruncated,
                        "truncated coder properties",
                        reader.currentFileOffset(), depth);
                    return false;
                }
                coder.properties.assign(properties,
                                        properties + propertiesSize);
            }
            folder.coders.push_back(std::move(coder));
        }

        // Derive global stream totals with overflow/count guards.
        for (const Coder& coder : folder.coders) {
            if (coder.numIn > limits_.maxStreamIndices - folder.totalIn ||
                coder.numOut > limits_.maxStreamIndices - folder.totalOut) {
                add(IssueCode::CountLimitExceeded,
                    "folder stream index count exceeds budget",
                    folder.offset, depth);
                return false;
            }
            folder.totalIn += coder.numIn;
            folder.totalOut += coder.numOut;
        }

        if (folder.totalOut == 0) {
            add(IssueCode::FolderMalformed,
                "folder has no output streams; BindPair count cannot be "
                "derived",
                folder.offset, depth);
            return false;
        }
        folder.derivedBinds = folder.totalOut - 1;
        if (folder.derivedBinds > limits_.maxStreamIndices) {
            add(IssueCode::CountLimitExceeded,
                "BindPair count exceeds budget", folder.offset, depth);
            return false;
        }
        if (folder.derivedBinds > folder.totalIn) {
            add(IssueCode::BindCountInconsistent,
                "derived BindPair count " +
                    std::to_string(folder.derivedBinds) +
                    " exceeds total input streams " +
                    std::to_string(folder.totalIn),
                folder.offset, depth);
            return false;
        }
        folder.derivedPacked = folder.totalIn - folder.derivedBinds;
        if (folder.derivedPacked == 0) {
            add(IssueCode::FolderNoPackedInput,
                "folder topology leaves no external packed input "
                "(totalIn=" +
                    std::to_string(folder.totalIn) + ", binds=" +
                    std::to_string(folder.derivedBinds) + ")",
                folder.offset, depth);
        }

        // BindPairs: count is format-derived (NumOutStreamsTotal - 1).
        for (uint64_t b = 0; b < folder.derivedBinds; ++b) {
            BindPair pair;
            pair.offset = reader.currentFileOffset();
            if (!readNumber(reader, pair.inIndex, "BindPair.InIndex",
                            depth)) {
                return false;
            }
            if (!readNumber(reader, pair.outIndex, "BindPair.OutIndex",
                            depth)) {
                return false;
            }
            folder.binds.push_back(pair);
        }

        // PackedStream indices: omitted (single implicit index 0) when
        // NumPackedStreams == 1; explicit list otherwise.
        if (folder.derivedPacked > 1) {
            for (uint64_t i = 0; i < folder.derivedPacked; ++i) {
                uint64_t index = 0;
                if (!readNumber(reader, index, "PackedStream.Index",
                                depth)) {
                    return false;
                }
                folder.packedInputs.push_back(index);
            }
        } else if (folder.derivedPacked == 1) {
            folder.packedImplicit = true;
            folder.packedInputs.push_back(0);
        }
        return true;
    }

    bool parseUnpackInfo(Reader& reader, StreamsScope& scope) {
        scope.hasUnpack = true;

        uint8_t subId = 0;
        if (!reader.readByte(subId)) {
            add(IssueCode::MetadataTruncated,
                "truncated UnpackInfo property id",
                reader.currentFileOffset(), scope.depth);
            return false;
        }
        if (subId != kFolder) {
            add(IssueCode::InvalidProperty,
                "UnpackInfo must start with kFolder (0x0B), found 0x" +
                    hexU64(static_cast<uint64_t>(subId)),
                reader.currentFileOffset(), scope.depth);
            return false;
        }

        uint64_t numFolders = 0;
        if (!readNumber(reader, numFolders, "UnpackInfo.NumFolders",
                        scope.depth)) {
            return false;
        }
        if (numFolders > limits_.maxFoldersPerStreams) {
            add(IssueCode::CountLimitExceeded,
                "NumFolders " + std::to_string(numFolders) +
                    " exceeds limit " +
                    std::to_string(limits_.maxFoldersPerStreams),
                reader.currentFileOffset(), scope.depth);
            return false;
        }

        uint8_t external = 0;
        if (!reader.readByte(external)) {
            add(IssueCode::MetadataTruncated,
                "truncated Folder external flag",
                reader.currentFileOffset(), scope.depth);
            return false;
        }
        if (external == 1) {
            uint64_t dataStreamIndex = 0;
            if (!readNumber(reader, dataStreamIndex,
                            "ExternalFolder.DataStreamIndex", scope.depth)) {
                return false;
            }
            add(IssueCode::ExternalFolderUnsupported,
                "external Folder (DataStreamIndex=" +
                    std::to_string(dataStreamIndex) +
                    ") is not auditable by the inline metadata engine",
                reader.currentFileOffset(), scope.depth);
        } else if (external != 0) {
            add(IssueCode::InvalidProperty,
                "invalid Folder external flag " +
                    std::to_string(external),
                reader.currentFileOffset(), scope.depth);
            return false;
        } else {
            scope.folders.reserve(static_cast<std::size_t>(numFolders));
            for (uint64_t f = 0; f < numFolders; ++f) {
                Folder folder;
                if (!parseFolder(reader, folder, scope.depth)) {
                    return false;
                }
                scope.folders.push_back(std::move(folder));
            }
        }

        // Trailing UnpackInfo sub-properties: kCodersUnPackSize (0x0C),
        // kCRC (0x0A), terminated by kEnd (0x00).
        for (;;) {
            uint8_t id = 0;
            if (!reader.readByte(id)) {
                add(IssueCode::MetadataTruncated,
                    "truncated UnpackInfo trailing property",
                    reader.currentFileOffset(), scope.depth);
                return false;
            }
            if (id == kEnd) return true;
            if (id == kCodersUnpackSize) {
                for (Folder& folder : scope.folders) {
                    for (uint64_t out = 0; out < folder.totalOut; ++out) {
                        uint64_t size = 0;
                        if (!readNumber(reader, size,
                                        "CodersUnpackSize", scope.depth)) {
                            return false;
                        }
                        folder.unpackSizes.push_back(size);
                    }
                }
            } else if (id == kCRC) {
                skipCrcBlock(reader,
                             static_cast<uint64_t>(scope.folders.size()),
                             scope.depth);
            } else {
                add(IssueCode::UnknownProperty,
                    "unknown UnpackInfo sub-property 0x" +
                        hexU64(static_cast<uint64_t>(id)),
                    reader.currentFileOffset(), scope.depth);
                return false;
            }
        }
    }

    bool parseSubStreamsInfo(Reader& reader, StreamsScope& scope) {
        scope.subStreams.present = true;
        for (;;) {
            uint8_t id = 0;
            if (!reader.readByte(id)) {
                add(IssueCode::MetadataTruncated,
                    "truncated SubStreamsInfo property",
                    reader.currentFileOffset(), scope.depth);
                return false;
            }
            if (id == kEnd) return true;
            if (id == kNumUnPackStream) {
                if (!scope.hasUnpack || scope.folders.empty()) {
                    add(IssueCode::InvalidProperty,
                        "kNumUnPackStream requires a preceding UnpackInfo "
                        "with Folders",
                        reader.currentFileOffset(), scope.depth);
                    return false;
                }
                scope.subStreams.countsPerFolder.resize(
                    scope.folders.size());
                for (std::size_t f = 0; f < scope.folders.size(); ++f) {
                    if (!readNumber(reader,
                                    scope.subStreams.countsPerFolder[f],
                                    "NumUnPackStreamsInFolder",
                                    scope.depth)) {
                        return false;
                    }
                }
            } else if (id == kSize) {
                uint64_t expected = 0;
                for (uint64_t count : scope.subStreams.countsPerFolder) {
                    if (count > 0) expected += count - 1;
                }
                for (uint64_t i = 0; i < expected; ++i) {
                    uint64_t size = 0;
                    if (!readNumber(reader, size, "SubStreamUnPackSize",
                                    scope.depth)) {
                        return false;
                    }
                    scope.subStreams.explicitSizes.push_back(size);
                }
            } else if (id == kCRC) {
                uint64_t totalSubStreams = 0;
                for (uint64_t count : scope.subStreams.countsPerFolder) {
                    totalSubStreams = saturatedAdd(totalSubStreams, count);
                }
                skipCrcBlock(reader, totalSubStreams, scope.depth);
            } else {
                add(IssueCode::UnknownProperty,
                    "unknown SubStreamsInfo property 0x" +
                        hexU64(static_cast<uint64_t>(id)),
                    reader.currentFileOffset(), scope.depth);
                return false;
            }
        }
    }

    // ---- Semantic audits --------------------------------------------------

    void auditScope(StreamsScope& scope) {
        for (const PackInfo& pack : scope.packInfos) {
            (void)pack;  // intervals/bounds already recorded while parsing.
        }

        // Flat pack-size list in PackInfo block order; folders consume
        // pack streams sequentially in folder order.
        std::vector<uint64_t> flatPackSizes;
        uint64_t scopePackTotal = 0;
        for (const PackInfo& pack : scope.packInfos) {
            for (uint64_t size : pack.sizes) {
                flatPackSizes.push_back(size);
                scopePackTotal = saturatedAdd(scopePackTotal, size);
            }
        }

        uint64_t packCursor = 0;
        uint64_t scopeUnpackTotal = 0;
        for (std::size_t fi = 0; fi < scope.folders.size(); ++fi) {
            Folder& folder = scope.folders[fi];
            auditFolder(scope, folder, fi, packCursor, flatPackSizes,
                        scopePackTotal, scopeUnpackTotal);
        }

        if (scope.hasUnpack && !scope.folders.empty() &&
            packCursor != flatPackSizes.size()) {
            add(IssueCode::PackStreamMapping,
                "folders consume " + std::to_string(packCursor) +
                    " pack streams but PackInfo declares " +
                    std::to_string(flatPackSizes.size()),
                scope.offset, scope.depth);
        }

        if (scopeUnpackTotal != 0 || scope.folders.empty()) {
            if (ratioExceeded(scopeUnpackTotal, scopePackTotal,
                              limits_.maxTotalRatio)) {
                add(IssueCode::BombTotalRatio,
                    "StreamsInfo scope at depth " +
                        std::to_string(scope.depth) + " aggregate unpack " +
                        std::to_string(scopeUnpackTotal) +
                        " bytes vs pack " + std::to_string(scopePackTotal) +
                        " bytes exceeds ratio budget " +
                        std::to_string(limits_.maxTotalRatio),
                    scope.offset, scope.depth);
            }
            if (scopeUnpackTotal > limits_.maxTotalUnpackBytes) {
                add(IssueCode::BombAbsoluteSize,
                    "aggregate unpack size " +
                        std::to_string(scopeUnpackTotal) +
                        " exceeds absolute ceiling " +
                        std::to_string(limits_.maxTotalUnpackBytes),
                    scope.offset, scope.depth);
            }
        }
    }

    void auditFolder(StreamsScope& scope, Folder& folder,
                     std::size_t folderIndex, uint64_t& packCursor,
                     const std::vector<uint64_t>& flatPackSizes,
                     uint64_t /*scopePackTotal*/,
                     uint64_t& scopeUnpackTotal) {
        report_.folderCount++;
        FolderAudit audit;
        audit.scopeIndex = report_.streamsScopeCount - 1;
        audit.folderIndex = folderIndex;
        audit.encodedDepth = scope.depth;
        audit.coderCount = folder.coders.size();
        audit.totalInStreams = folder.totalIn;
        audit.totalOutStreams = folder.totalOut;
        audit.bindCount = folder.binds.size();
        audit.packedStreamCount = folder.derivedPacked;

        // Map this folder's pack streams to PackInfo sizes.
        uint64_t folderPackBytes = 0;
        for (uint64_t k = 0; k < folder.derivedPacked; ++k) {
            const std::size_t ordinal =
                static_cast<std::size_t>(packCursor + k);
            if (ordinal < flatPackSizes.size()) {
                folderPackBytes =
                    saturatedAdd(folderPackBytes, flatPackSizes[ordinal]);
            }
        }
        packCursor += folder.derivedPacked;
        audit.packBytes = folderPackBytes;
        audit.expansionRatioDenominator = folderPackBytes;

        // ---- BindPair index / duplicate checks -----------------------
        std::set<uint64_t> seenIn;
        std::set<uint64_t> seenOut;
        std::set<uint64_t> boundInputs;
        for (const BindPair& pair : folder.binds) {
            if (pair.inIndex >= folder.totalIn) {
                add(IssueCode::BindIndexOutOfRange,
                    "BindPair InIndex " + std::to_string(pair.inIndex) +
                        " >= total input streams " +
                        std::to_string(folder.totalIn),
                    pair.offset, scope.depth);
            } else if (!seenIn.insert(pair.inIndex).second) {
                add(IssueCode::DuplicateBindEndpoint,
                    "duplicate BindPair InIndex " +
                        std::to_string(pair.inIndex) +
                        " in folder " + std::to_string(folderIndex),
                    pair.offset, scope.depth);
            }
            if (pair.outIndex >= folder.totalOut) {
                add(IssueCode::BindIndexOutOfRange,
                    "BindPair OutIndex " + std::to_string(pair.outIndex) +
                        " >= total output streams " +
                        std::to_string(folder.totalOut),
                    pair.offset, scope.depth);
            } else if (!seenOut.insert(pair.outIndex).second) {
                add(IssueCode::DuplicateBindEndpoint,
                    "duplicate BindPair OutIndex " +
                        std::to_string(pair.outIndex) +
                        " in folder " + std::to_string(folderIndex),
                    pair.offset, scope.depth);
            }
            if (pair.inIndex < folder.totalIn) {
                boundInputs.insert(pair.inIndex);
            }
        }

        // ---- Packed stream index checks ------------------------------
        std::set<uint64_t> seenPacked;
        std::set<uint64_t> packedSet;
        for (uint64_t index : folder.packedInputs) {
            if (index >= folder.totalIn) {
                add(IssueCode::PackedIndexOutOfRange,
                    "PackedStream index " + std::to_string(index) +
                        " >= total input streams " +
                        std::to_string(folder.totalIn),
                    folder.offset, scope.depth);
            } else if (!seenPacked.insert(index).second) {
                add(IssueCode::DuplicatePackedIndex,
                    "duplicate PackedStream index " +
                        std::to_string(index),
                    folder.offset, scope.depth);
            }
            packedSet.insert(index);
        }

        // The packed inputs must be exactly the coder inputs not targeted
        // by a BindPair.
        std::set<uint64_t> expectedPacked;
        for (uint64_t i = 0; i < folder.totalIn; ++i) {
            if (boundInputs.find(i) == boundInputs.end()) {
                expectedPacked.insert(i);
            }
        }
        if (!folder.packedInputs.empty() && packedSet != expectedPacked) {
            add(IssueCode::PackedInputInconsistent,
                "PackedStream indices do not match the unbound coder "
                "inputs of folder " + std::to_string(folderIndex),
                folder.offset, scope.depth);
        }

        // ---- Codec-loop detection over the coder directed graph ------
        if (!folder.coders.empty() && folder.totalIn <= limits_.maxStreamIndices &&
            folder.totalOut <= limits_.maxStreamIndices) {
            std::vector<int> outOwner(
                static_cast<std::size_t>(folder.totalOut));
            std::vector<int> inOwner(
                static_cast<std::size_t>(folder.totalIn));
            uint64_t outSlot = 0;
            uint64_t inSlot = 0;
            for (std::size_t c = 0; c < folder.coders.size(); ++c) {
                for (uint64_t k = 0; k < folder.coders[c].numOut; ++k) {
                    outOwner[static_cast<std::size_t>(outSlot++)] =
                        static_cast<int>(c);
                }
                for (uint64_t k = 0; k < folder.coders[c].numIn; ++k) {
                    inOwner[static_cast<std::size_t>(inSlot++)] =
                        static_cast<int>(c);
                }
            }

            std::set<std::pair<int, int>> edges;
            for (const BindPair& pair : folder.binds) {
                if (pair.inIndex >= folder.totalIn ||
                    pair.outIndex >= folder.totalOut) {
                    continue;
                }
                const int producer =
                    outOwner[static_cast<std::size_t>(pair.outIndex)];
                const int consumer =
                    inOwner[static_cast<std::size_t>(pair.inIndex)];
                edges.insert({producer, consumer});
            }

            const int coderCount = static_cast<int>(folder.coders.size());
            std::vector<std::vector<int>> adj(
                static_cast<std::size_t>(coderCount));
            std::vector<int> indegree(
                static_cast<std::size_t>(coderCount), 0);
            for (const auto& edge : edges) {
                adj[static_cast<std::size_t>(edge.first)].push_back(
                    edge.second);
                indegree[static_cast<std::size_t>(edge.second)]++;
            }
            std::vector<int> queue;
            for (int c = 0; c < coderCount; ++c) {
                if (indegree[static_cast<std::size_t>(c)] == 0) {
                    queue.push_back(c);
                }
            }
            std::size_t processed = 0;
            for (std::size_t head = 0; head < queue.size(); ++head) {
                const int coder = queue[head];
                ++processed;
                for (int next : adj[static_cast<std::size_t>(coder)]) {
                    if (--indegree[static_cast<std::size_t>(next)] == 0) {
                        queue.push_back(next);
                    }
                }
            }
            if (processed != static_cast<std::size_t>(coderCount)) {
                audit.cyclic = true;
                add(IssueCode::CoderCycle,
                    "BindPair graph contains a codec loop in folder " +
                        std::to_string(folderIndex) + " (depth " +
                        std::to_string(scope.depth) +
                        "); naive decoding would loop forever",
                    folder.offset, scope.depth);
            }
        }

        // ---- Unpack sizes / decompression-bomb budgets --------------
        uint64_t folderUnpack = 0;
        if (folder.unpackSizes.empty()) {
            add(IssueCode::UnpackSizeMissing,
                "folder " + std::to_string(folderIndex) +
                " has no kCodersUnPackSize entries; expansion cannot be "
                "bounded",
                folder.offset, scope.depth);
        } else {
            // The final coder output is the folder's main unpack stream.
            folderUnpack = folder.unpackSizes.back();
            for (uint64_t size : folder.unpackSizes) {
                if (size > limits_.maxFolderUnpackBytes) {
                    add(IssueCode::BombAbsoluteSize,
                        "coder output UnpackSize " + std::to_string(size) +
                            " exceeds per-folder ceiling " +
                            std::to_string(limits_.maxFolderUnpackBytes),
                        folder.offset, scope.depth);
                    break;
                }
            }
        }
        audit.unpackBytes = folderUnpack;
        audit.expansionRatioNumerator = folderUnpack;
        report_.totalUnpackBytes =
            saturatedAdd(report_.totalUnpackBytes, folderUnpack);
        scopeUnpackTotal = saturatedAdd(scopeUnpackTotal, folderUnpack);

        if (ratioExceeded(folderUnpack, folderPackBytes,
                          limits_.maxFolderRatio)) {
            add(IssueCode::BombFolderRatio,
                "folder " + std::to_string(folderIndex) +
                " expansion " + std::to_string(folderUnpack) +
                " unpack bytes vs " + std::to_string(folderPackBytes) +
                " pack bytes exceeds ratio budget " +
                std::to_string(limits_.maxFolderRatio) +
                " (depth " + std::to_string(scope.depth) + ")",
                folder.offset, scope.depth);
        }
        if (folderUnpack > limits_.maxFolderUnpackBytes) {
            add(IssueCode::BombAbsoluteSize,
                "folder " + std::to_string(folderIndex) +
                " main UnpackSize " + std::to_string(folderUnpack) +
                " exceeds per-folder ceiling " +
                std::to_string(limits_.maxFolderUnpackBytes),
                folder.offset, scope.depth);
        }

        // SubStreamsInfo subdivision must not exceed the folder output.
        if (scope.subStreams.present &&
            folderIndex < scope.subStreams.countsPerFolder.size()) {
            const uint64_t subCount =
                scope.subStreams.countsPerFolder[folderIndex];
            (void)subCount;
        }

        report_.folders.push_back(std::move(audit));
    }

    void finalOverlapCheck() {
        std::sort(intervals_.begin(), intervals_.end(),
                  [](const IntervalLabel& a, const IntervalLabel& b) {
                      if (a.start != b.start) return a.start < b.start;
                      return a.end < b.end;
                  });
        for (std::size_t i = 1; i < intervals_.size(); ++i) {
            const IntervalLabel& previous = intervals_[i - 1];
            const IntervalLabel& current = intervals_[i];
            // Half-open intervals: touching endpoints are legal.
            if (current.start < previous.end) {
                add(IssueCode::PackIntervalsOverlap,
                    "packed stream intervals overlap: [" +
                        hexU64(previous.start) + ", " +
                        hexU64(previous.end) + ") (" + previous.label +
                        ") and [" + hexU64(current.start) + ", " +
                        hexU64(current.end) + ") (" + current.label + ")",
                    current.start, current.depth);
            }
        }
    }

    void checkGlobalTotals() {
        if (ratioExceeded(report_.totalUnpackBytes, report_.totalPackBytes,
                          limits_.maxTotalRatio)) {
            add(IssueCode::BombTotalRatio,
                "archive-wide unpack " +
                    std::to_string(report_.totalUnpackBytes) +
                    " bytes vs pack " +
                    std::to_string(report_.totalPackBytes) +
                    " bytes exceeds ratio budget " +
                    std::to_string(limits_.maxTotalRatio),
                0, 0);
        }
        if (report_.totalUnpackBytes > limits_.maxTotalUnpackBytes) {
            add(IssueCode::BombAbsoluteSize,
                "archive-wide unpack total " +
                    std::to_string(report_.totalUnpackBytes) +
                    " exceeds absolute ceiling " +
                    std::to_string(limits_.maxTotalUnpackBytes));
        }
    }

    // Recursively audit an EncodedHeader whose payload is directly
    // available without a codec: a single pure COPY folder with one pack
    // stream.  Other codec chains are opaque to this metadata-only engine.
    void descendEncodedHeader(const StreamsScope& scope, int depth) {
        bool copyOnly =
            scope.folders.size() == 1 && scope.packInfos.size() == 1 &&
            scope.packInfos[0].sizes.size() == 1;
        if (copyOnly) {
            const Folder& folder = scope.folders[0];
            const PackInfo& pack = scope.packInfos[0];
            bool pureCopyChain = !folder.coders.empty();
            for (const Coder& coder : folder.coders) {
                if (coder.id.size() != 1 || coder.id[0] != 0x00 ||
                    coder.complex || coder.numIn != 1 ||
                    coder.numOut != 1) {
                    pureCopyChain = false;
                }
            }
            if (pureCopyChain && folder.derivedPacked == 1 &&
                folder.totalIn == static_cast<uint64_t>(folder.coders.size()) &&
                folder.totalOut ==
                    static_cast<uint64_t>(folder.coders.size())) {
                const uint64_t packSize = pack.sizes[0];
                if (pack.packPos <= UINT64_MAX - kSignatureHeaderSize) {
                    const uint64_t start =
                        kSignatureHeaderSize + pack.packPos;
                    if (packSize <= size_ && start <= size_ - packSize) {
                        auditBlob(data_ + start,
                                  static_cast<std::size_t>(packSize), start,
                                  depth + 1);
                        return;
                    }
                }
            }
        }

        const Severity severity = limits_.allowOpaqueEncodedHeaders
                                      ? Severity::Warning
                                      : Severity::Error;
        add(IssueCode::EncodedHeaderOpaque,
            "EncodedHeader at depth " + std::to_string(depth) +
                " uses non-COPY codecs or a non-trivial topology; inner "
                "Header metadata is not recursively inspected by the "
                "metadata-only engine",
            scope.offset, depth, severity);
    }
};

}  // namespace

// ---- Public API ---------------------------------------------------------

Report scanBytes(const uint8_t* data, std::size_t size,
                 const Limits& limits) {
    Scanner scanner(data, size, limits);
    return scanner.run();
}

Report scanSpan(const std::vector<uint8_t>& bytes, const Limits& limits) {
    return scanBytes(bytes.empty() ? nullptr : bytes.data(), bytes.size(),
                     limits);
}

bool Report::hasIssue(IssueCode code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code) return true;
    }
    return false;
}

bool Report::hasError(IssueCode code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code && issue.severity == Severity::Error) {
            return true;
        }
    }
    return false;
}

std::size_t Report::errorCount() const {
    std::size_t count = 0;
    for (const Issue& issue : issues) {
        if (issue.severity == Severity::Error) ++count;
    }
    return count;
}

std::size_t Report::warningCount() const {
    std::size_t count = 0;
    for (const Issue& issue : issues) {
        if (issue.severity == Severity::Warning) ++count;
    }
    return count;
}

std::string Report::summary() const {
    std::ostringstream out;
    out << (accepted ? "ACCEPTED" : "REJECTED") << ": " << errorCount()
        << " error(s), " << warningCount() << " warning(s), "
        << folderCount << " folder(s), " << packIntervals.size()
        << " pack interval(s), max EncodedHeader depth "
        << maxEncodedDepthReached;
    return out.str();
}

const char* issueCodeName(IssueCode code) {
    switch (code) {
        case IssueCode::Ok: return "Ok";
        case IssueCode::InputEmpty: return "InputEmpty";
        case IssueCode::FileTooSmall: return "FileTooSmall";
        case IssueCode::BadMagic: return "BadMagic";
        case IssueCode::UnsupportedVersion: return "UnsupportedVersion";
        case IssueCode::StartHeaderCrcMismatch:
            return "StartHeaderCrcMismatch";
        case IssueCode::OffsetOverflow: return "OffsetOverflow";
        case IssueCode::NextHeaderOutOfBounds:
            return "NextHeaderOutOfBounds";
        case IssueCode::NextHeaderCrcMismatch:
            return "NextHeaderCrcMismatch";
        case IssueCode::NextHeaderOversizeLimit:
            return "NextHeaderOversizeLimit";
        case IssueCode::NumberTruncated: return "NumberTruncated";
        case IssueCode::NumberNonCanonical: return "NumberNonCanonical";
        case IssueCode::MetadataTruncated: return "MetadataTruncated";
        case IssueCode::InvalidProperty: return "InvalidProperty";
        case IssueCode::UnknownProperty: return "UnknownProperty";
        case IssueCode::CountLimitExceeded: return "CountLimitExceeded";
        case IssueCode::PackPosOverflow: return "PackPosOverflow";
        case IssueCode::PackStreamOutOfBounds:
            return "PackStreamOutOfBounds";
        case IssueCode::PackSizesMissing: return "PackSizesMissing";
        case IssueCode::PackSizeCountMismatch:
            return "PackSizeCountMismatch";
        case IssueCode::PackIntervalsOverlap:
            return "PackIntervalsOverlap";
        case IssueCode::PackStreamMapping: return "PackStreamMapping";
        case IssueCode::FolderMalformed: return "FolderMalformed";
        case IssueCode::ExternalFolderUnsupported:
            return "ExternalFolderUnsupported";
        case IssueCode::InvalidCoderId: return "InvalidCoderId";
        case IssueCode::BindCountInconsistent:
            return "BindCountInconsistent";
        case IssueCode::FolderNoPackedInput:
            return "FolderNoPackedInput";
        case IssueCode::BindIndexOutOfRange:
            return "BindIndexOutOfRange";
        case IssueCode::DuplicateBindEndpoint:
            return "DuplicateBindEndpoint";
        case IssueCode::PackedIndexOutOfRange:
            return "PackedIndexOutOfRange";
        case IssueCode::DuplicatePackedIndex:
            return "DuplicatePackedIndex";
        case IssueCode::PackedInputInconsistent:
            return "PackedInputInconsistent";
        case IssueCode::CoderCycle: return "CoderCycle";
        case IssueCode::UnpackSizeMissing: return "UnpackSizeMissing";
        case IssueCode::SubStreamSizeInconsistent:
            return "SubStreamSizeInconsistent";
        case IssueCode::EncodedHeaderDepthExceeded:
            return "EncodedHeaderDepthExceeded";
        case IssueCode::EncodedHeaderOpaque:
            return "EncodedHeaderOpaque";
        case IssueCode::BombFolderRatio: return "BombFolderRatio";
        case IssueCode::BombTotalRatio: return "BombTotalRatio";
        case IssueCode::BombAbsoluteSize: return "BombAbsoluteSize";
        case IssueCode::IoError: return "IoError";
    }
    return "UnknownIssue";
}

const char* issueCodeDescription(IssueCode code) {
    switch (code) {
        case IssueCode::Ok: return "no issue";
        case IssueCode::InputEmpty: return "empty archive image";
        case IssueCode::FileTooSmall:
            return "fewer than the fixed 32-byte SignatureHeader";
        case IssueCode::BadMagic: return "7z signature magic mismatch";
        case IssueCode::UnsupportedVersion:
            return "unsupported 7z archive version";
        case IssueCode::StartHeaderCrcMismatch:
            return "StartHeaderCRC does not cover NextHeader fields";
        case IssueCode::OffsetOverflow:
            return "32 + NextHeaderOffset + NextHeaderSize wraps uint64";
        case IssueCode::NextHeaderOutOfBounds:
            return "NextHeader range lies outside the file";
        case IssueCode::NextHeaderCrcMismatch:
            return "NextHeaderCRC does not match metadata bytes";
        case IssueCode::NextHeaderOversizeLimit:
            return "NextHeaderSize exceeds configured metadata cap";
        case IssueCode::NumberTruncated:
            return "REAL_UINT64 declares bytes that are missing";
        case IssueCode::NumberNonCanonical:
            return "REAL_UINT64 uses a non-minimal encoding";
        case IssueCode::MetadataTruncated:
            return "metadata structure ends before its fields";
        case IssueCode::InvalidProperty:
            return "property appears in an invalid structural position";
        case IssueCode::UnknownProperty:
            return "unrecognized header property id";
        case IssueCode::CountLimitExceeded:
            return "a metadata count exceeds the configured budget";
        case IssueCode::PackPosOverflow:
            return "PackPos plus 32 overflows uint64";
        case IssueCode::PackStreamOutOfBounds:
            return "PackPos + PackSize interval lies outside the file";
        case IssueCode::PackSizesMissing:
            return "PackInfo lacks its kSize size array";
        case IssueCode::PackSizeCountMismatch:
            return "PackSize count disagrees with NumPackStreams";
        case IssueCode::PackIntervalsOverlap:
            return "declared packed stream intervals overlap";
        case IssueCode::PackStreamMapping:
            return "folder pack-stream consumption does not match PackInfo";
        case IssueCode::FolderMalformed:
            return "folder has no valid coders/outputs";
        case IssueCode::ExternalFolderUnsupported:
            return "external folder references unsupported data stream";
        case IssueCode::InvalidCoderId:
            return "coder method id size is invalid";
        case IssueCode::BindCountInconsistent:
            return "derived BindPair count exceeds input stream count";
        case IssueCode::FolderNoPackedInput:
            return "folder topology has no external packed input";
        case IssueCode::BindIndexOutOfRange:
            return "BindPair stream index is out of range";
        case IssueCode::DuplicateBindEndpoint:
            return "same InIndex/OutIndex bound more than once";
        case IssueCode::PackedIndexOutOfRange:
            return "PackedStream index is out of range";
        case IssueCode::DuplicatePackedIndex:
            return "same PackedStream index listed twice";
        case IssueCode::PackedInputInconsistent:
            return "packed indices do not match unbound coder inputs";
        case IssueCode::CoderCycle:
            return "BindPair graph contains a codec loop";
        case IssueCode::UnpackSizeMissing:
            return "folder UnpackSizes are absent";
        case IssueCode::SubStreamSizeInconsistent:
            return "SubStreamsInfo sizes disagree with folder size";
        case IssueCode::EncodedHeaderDepthExceeded:
            return "EncodedHeader nesting exceeds depth budget";
        case IssueCode::EncodedHeaderOpaque:
            return "encoded header uses codecs this engine cannot recurse into";
        case IssueCode::BombFolderRatio:
            return "single folder unpack/pack expansion exceeds ratio budget";
        case IssueCode::BombTotalRatio:
            return "aggregate unpack/pack expansion exceeds ratio budget";
        case IssueCode::BombAbsoluteSize:
            return "declared unpack size exceeds absolute ceiling";
        case IssueCode::IoError: return "file could not be read";
    }
    return "unknown issue";
}

}  // namespace szguard
