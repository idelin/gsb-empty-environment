// RPM v4 static vulnerability scanner.
//
// Implements the layered binary grammar and every cross-table check required
// by the task specification.  All input access is bounds checked; malformed
// images produce Findings instead of triggering out-of-bounds reads.

#include "rpmscan/rpmscan.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace rpmscan {

namespace {

// ---------------------------------------------------------------------------
// Protocol constants (big-endian on disk).
// ---------------------------------------------------------------------------

constexpr std::uint8_t kLeadMagic[4] = {0xED, 0xAB, 0xEE, 0xDB};
constexpr std::uint32_t kHeaderMagic = 0x8EADE801u;
constexpr std::size_t kLeadSize = 96;
constexpr std::size_t kHeaderIntroSize = 16;
constexpr std::size_t kIndexEntrySize = 16;
constexpr std::size_t kRegionTrailerSize = 16;
constexpr std::size_t kAlignment = 8;

// RPM index entry types.
constexpr std::uint32_t kTypeChar = 1;
constexpr std::uint32_t kTypeInt8 = 2;
constexpr std::uint32_t kTypeInt16 = 3;
constexpr std::uint32_t kTypeInt32 = 4;
constexpr std::uint32_t kTypeInt64 = 5;
constexpr std::uint32_t kTypeString = 6;
constexpr std::uint32_t kTypeBin = 7;
constexpr std::uint32_t kTypeStringArray = 8;
constexpr std::uint32_t kTypeI18NString = 9;

// Signature header tags.
constexpr std::uint32_t kSigTagSize = 1000;
constexpr std::uint32_t kSigTagSha256 = 273;
constexpr std::uint32_t kSigTagHeaderSignatures = 62;
constexpr std::uint32_t kSigTagPayloadSize = 1019;

// Main header tags.
constexpr std::uint32_t kTagHeaderImmutable = 63;
constexpr std::uint32_t kTagFileSizes = 1028;
constexpr std::uint32_t kTagFileModes = 1030;
constexpr std::uint32_t kTagDirIndexes = 1116;
constexpr std::uint32_t kTagBaseNames = 1117;
constexpr std::uint32_t kTagDirNames = 1118;
constexpr std::uint32_t kTagLongFileSizes = 5008;

struct Image {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

std::uint16_t readBe16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

std::uint32_t readBe32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

std::int32_t readBe32Signed(const std::uint8_t* p) {
    return static_cast<std::int32_t>(readBe32(p));
}

std::uint64_t readBe64(const std::uint8_t* p) {
    return (static_cast<std::uint64_t>(readBe32(p)) << 32) |
           static_cast<std::uint64_t>(readBe32(p + 4));
}

std::size_t alignUp(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

std::string tagLabel(const std::string& role, std::uint32_t tag) {
    const char* name = nullptr;
    if (role == "signature") {
        switch (tag) {
        case kSigTagHeaderSignatures: name = "RPMSIGTAG_HEADERSIGNATURES"; break;
        case kSigTagSha256:          name = "RPMSIGTAG_SHA256"; break;
        case kSigTagSize:            name = "RPMSIGTAG_SIZE"; break;
        case kSigTagPayloadSize:     name = "RPMSIGTAG_PAYLOADSIZE"; break;
        default: break;
        }
    } else if (role == "main") {
        switch (tag) {
        case kTagHeaderImmutable: name = "RPMTAG_HEADERIMMUTABLE"; break;
        case 1000:                name = "RPMTAG_NAME"; break;
        case 1001:                name = "RPMTAG_VERSION"; break;
        case 1002:                name = "RPMTAG_RELEASE"; break;
        case kTagFileSizes:       name = "RPMTAG_FILESIZES"; break;
        case kTagFileModes:       name = "RPMTAG_FILEMODES"; break;
        case kTagDirIndexes:      name = "RPMTAG_DIRINDEXES"; break;
        case kTagBaseNames:       name = "RPMTAG_BASENAMES"; break;
        case kTagDirNames:        name = "RPMTAG_DIRNAMES"; break;
        case kTagLongFileSizes:   name = "RPMTAG_LONGFILESIZES"; break;
        default: break;
        }
    }
    if (name != nullptr) {
        return std::string(name) + "(" + std::to_string(tag) + ")";
    }
    return "TAG(" + std::to_string(tag) + ")";
}

std::uint32_t elementSize(std::uint32_t type) {
    switch (type) {
    case kTypeChar:
    case kTypeInt8:
        return 1;
    case kTypeInt16:
        return 2;
    case kTypeInt32:
        return 4;
    case kTypeInt64:
        return 8;
    default:
        return 0;  // variable-length string / binary handled separately.
    }
}

bool isStringType(std::uint32_t type) {
    return type == kTypeString || type == kTypeStringArray ||
           type == kTypeI18NString;
}

bool isHex64(const std::string& s) {
    if (s.size() != 64) {
        return false;
    }
    for (char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool containsParentComponent(const std::string& path) {
    std::size_t begin = 0;
    while (begin <= path.size()) {
        const std::size_t slash = path.find('/', begin);
        const std::string component =
            path.substr(begin, slash == std::string::npos ? std::string::npos
                                                          : slash - begin);
        if (component == "..") {
            return true;
        }
        if (slash == std::string::npos) {
            break;
        }
        begin = slash + 1;
    }
    return false;
}

struct Interval {
    std::size_t entryIndex = 0;
    std::uint32_t tag = 0;
    std::uint64_t lo = 0;
    std::uint64_t hi = 0;  // exclusive
};

class Scanner {
public:
    Scanner(const std::uint8_t* data, std::size_t size)
        : image_{data, size} {}

    ScanResult run() {
        result_.fileSize = image_.size;

        if (image_.data == nullptr || image_.size < kLeadSize) {
            add(Code::FileTooShort, Severity::Critical, "lead", "Lead(96)",
                "image is shorter than the 96-byte RPM Lead", 0);
            finalize();
            return result_;
        }

        checkLead();

        result_.signatureOffset = kLeadSize;
        HeaderInfo signature;
        const bool sigOk = parseHeader(kLeadSize, "signature",
                                       kSigTagHeaderSignatures, signature);
        if (sigOk) {
            result_.headers.push_back(signature);
            result_.signatureHeaderEnd = signature.headerEnd;
        }

        const std::size_t mainOffset =
            alignUp(signature.headerEnd, kAlignment);
        result_.mainOffset = mainOffset;

        if (!sigOk) {
            // The Signature Header framing itself is unrecoverable; the
            // parseHeader call already recorded the fatal diagnostic.
            finalize();
            return result_;
        }

        if (mainOffset > image_.size) {
            add(Code::HeaderTruncated, Severity::Critical, "main",
                "Main Header",
                "Main Header starts at offset " + std::to_string(mainOffset) +
                    " which is beyond the end of the image (" +
                    std::to_string(image_.size) + " bytes)",
                mainOffset <= image_.size ? mainOffset : image_.size);
            finalize();
            return result_;
        }

        HeaderInfo main;
        const bool mainOk =
            parseHeader(mainOffset, "main", kTagHeaderImmutable, main);
        if (mainOk) {
            result_.headers.push_back(main);
            result_.mainHeaderEnd = main.headerEnd;
            result_.payloadOffset = main.headerEnd;
            result_.payloadSize = image_.size - main.headerEnd;
            checkSignatureSizes(signature);
            checkSha256(signature, main);
            checkFileTable(main);
        }

        finalize();
        return result_;
    }

private:
    Image image_;
    ScanResult result_;

    void add(Code code, Severity severity, const std::string& section,
             const std::string& tag, const std::string& message,
             std::uint64_t fileOffset) {
        result_.findings.push_back(
            Finding{code, severity, section, tag, message, fileOffset});
    }

    void addError(Code code, const std::string& section,
                  const std::string& tag, const std::string& message,
                  std::uint64_t fileOffset) {
        add(code, Severity::Error, section, tag, message, fileOffset);
    }

    void finalize() {
        result_.accepted = result_.rejectionCount() == 0;
    }

    // ------------------------------------------------------------------ Lead

    void checkLead() {
        const std::uint8_t* lead = image_.data;
        if (std::memcmp(lead, kLeadMagic, sizeof(kLeadMagic)) != 0) {
            addError(Code::LeadMagic, "lead", "Lead magic",
                     "lead magic must be ED AB EE DB", 0);
        }
        if (lead[4] != 3 || lead[5] != 0) {
            addError(Code::LeadVersion, "lead", "Lead version",
                     "lead version must be major=3 minor=0, got major=" +
                         std::to_string(lead[4]) + " minor=" +
                         std::to_string(lead[5]),
                     4);
        }
        const std::uint16_t packageType = readBe16(lead + 6);
        if (packageType != 0 && packageType != 1) {
            addError(Code::LeadType, "lead", "Lead type",
                     "lead type must be 0 (binary) or 1 (source), got " +
                         std::to_string(packageType),
                     6);
        }
        if (std::memchr(lead + 10, 0, 66) == nullptr) {
            addError(Code::LeadNameNul, "lead", "Lead name[66]",
                     "lead name field is not NUL-terminated within 66 bytes",
                     10);
        }
        const std::uint16_t signatureType = readBe16(lead + 78);
        if (signatureType != 5) {
            addError(Code::LeadSignatureType, "lead",
                     "Lead signature_type",
                     "lead signature_type must be 5 (RPM), got " +
                         std::to_string(signatureType),
                     78);
        }
    }

    // --------------------------------------------------------------- Headers

    // Parses one Header structure.  Returns true when the complete intro +
    // index + data span is inside the image (semantic findings may still be
    // recorded).  On false the caller cannot reliably locate the next
    // section.
    bool parseHeader(std::size_t offset, const std::string& role,
                     std::uint32_t regionTag, HeaderInfo& info) {
        info.role = role;
        info.introOffset = offset;
        const std::string regionLabel = tagLabel(role, regionTag);

        if (offset > image_.size || image_.size - offset < kHeaderIntroSize) {
            add(Code::HeaderTruncated, Severity::Critical, role,
                "Header Intro",
                role + " header needs 16 intro bytes at offset " +
                    std::to_string(offset) + " but only " +
                    std::to_string(offset > image_.size
                                        ? 0
                                        : image_.size - offset) +
                    " remain",
                offset);
            return false;
        }

        const std::uint8_t* intro = image_.data + offset;
        if (readBe32(intro) != kHeaderMagic) {
            addError(Code::HeaderMagic, role, "Header Intro magic",
                     role + " header magic must be 8E AD E8 01", offset);
        }
        if (readBe32(intro + 4) != 0) {
            addError(Code::HeaderReserved, role, "Header Intro reserved",
                     role + " header reserved field must be 0x00000000",
                     offset + 4);
        }

        info.nindex = readBe32(intro + 8);
        info.hsize = readBe32(intro + 12);

        const std::uint64_t indexBytes =
            static_cast<std::uint64_t>(info.nindex) * kIndexEntrySize;
        const std::uint64_t span =
            kHeaderIntroSize + indexBytes + static_cast<std::uint64_t>(info.hsize);
        const std::uint64_t remaining =
            static_cast<std::uint64_t>(image_.size) -
            static_cast<std::uint64_t>(offset);
        if (span > remaining) {
            add(Code::HeaderTruncated, Severity::Critical, role,
                "Header span",
                role + " header claims " + std::to_string(info.nindex) +
                    " index entries and " + std::to_string(info.hsize) +
                    " data bytes (" + std::to_string(span) +
                    " total) but only " + std::to_string(remaining) +
                    " bytes remain at offset " + std::to_string(offset),
                offset);
            return false;
        }

        info.dataOffset = offset + kHeaderIntroSize +
                          static_cast<std::size_t>(indexBytes);
        info.headerEnd = offset + static_cast<std::size_t>(span);
        info.entries.reserve(info.nindex);

        const std::size_t indexBase = offset + kHeaderIntroSize;
        std::map<std::uint32_t, std::size_t> firstOccurrence;
        std::vector<Interval> intervals;
        intervals.reserve(info.nindex);
        bool regionFound = false;

        for (std::uint32_t i = 0; i < info.nindex; ++i) {
            const std::size_t entryOffset = indexBase + i * kIndexEntrySize;
            const std::uint8_t* rec = image_.data + entryOffset;
            IndexEntryInfo entry;
            entry.tag = readBe32(rec);
            entry.type = readBe32(rec + 4);
            entry.offset = readBe32Signed(rec + 8);
            entry.count = readBe32(rec + 12);
            info.entries.push_back(entry);

            auto [it, inserted] = firstOccurrence.emplace(entry.tag, i);
            if (!inserted) {
                addError(Code::DuplicateTag, role, tagLabel(role, entry.tag),
                         "tag " + std::to_string(entry.tag) + " occurs at index " +
                             std::to_string(it->second) + " and again at index " +
                             std::to_string(i) +
                             "; duplicate tags enable override/smuggling",
                         entryOffset);
            }

            if (entry.tag == regionTag) {
                regionFound = true;
                if (auto interval = validateRegion(role, regionTag, regionLabel,
                                                   info, i, entry)) {
                    intervals.push_back(*interval);
                }
            } else {
                validateDataEntry(role, info, i, entry, intervals);
            }
        }

        detectOverlaps(role, info, intervals);

        if (!regionFound) {
            addError(Code::RegionTagMissing, role, regionLabel,
                     role + " header does not contain the immutable region "
                            "tag " + regionLabel +
                            "; RPM v4 packages must carry the signed region "
                            "trailer",
                     offset);
        }
        return true;
    }

    // Validates a non-region index entry and records its data interval.
    void validateDataEntry(const std::string& role, const HeaderInfo& header,
                           std::size_t index, const IndexEntryInfo& entry,
                           std::vector<Interval>& intervals) {
        const std::string label = tagLabel(role, entry.tag);
        const std::uint64_t dataBase = header.dataOffset;
        const std::uint64_t hsize = header.hsize;
        const std::uint64_t recordOffset =
            header.introOffset + kHeaderIntroSize +
            static_cast<std::uint64_t>(index) * kIndexEntrySize;

        if (entry.type < kTypeChar || entry.type > kTypeI18NString) {
            addError(Code::UnknownTagType, role, label,
                     "unsupported index type " + std::to_string(entry.type) +
                         " for tag " + std::to_string(entry.tag),
                     recordOffset + 4);
            return;
        }

        if (isStringType(entry.type)) {
            validateStringEntry(role, header, index, entry, intervals);
            return;
        }

        if (entry.offset < 0) {
            addError(Code::NegativeDataOffset, role, label,
                     "non-region tag has signed negative data offset " +
                         std::to_string(entry.offset),
                     recordOffset + 8);
            return;
        }

        const std::uint64_t offset = static_cast<std::uint64_t>(entry.offset);
        const std::uint32_t elem = elementSize(entry.type);

        if (entry.type == kTypeInt16 && offset % 2u != 0) {
            addError(Code::MisalignedInteger, role, label,
                     "INT16 offset " + std::to_string(offset) +
                         " is not 2-byte aligned",
                     dataBase + offset);
        } else if (entry.type == kTypeInt32 && offset % 4u != 0) {
            addError(Code::MisalignedInteger, role, label,
                     "INT32 offset " + std::to_string(offset) +
                         " is not 4-byte aligned",
                     dataBase + offset);
        } else if (entry.type == kTypeInt64 && offset % 8u != 0) {
            addError(Code::MisalignedInteger, role, label,
                     "INT64 offset " + std::to_string(offset) +
                         " is not 8-byte aligned",
                     dataBase + offset);
        }

        std::uint64_t length = 0;
        if (__builtin_mul_overflow(static_cast<std::uint64_t>(entry.count),
                                   static_cast<std::uint64_t>(elem), &length)) {
            addError(Code::CountOverflow, role, label,
                     "count " + std::to_string(entry.count) + " * element size " +
                         std::to_string(elem) + " overflows 64 bits",
                     recordOffset + 12);
            return;
        }

        std::uint64_t end = 0;
        if (__builtin_add_overflow(offset, length, &end) || end > hsize) {
            addError(Code::DataRangeOutOfBounds, role, label,
                     "value interval [" + std::to_string(offset) + ", " +
                         std::to_string(end) + ") is outside data region of " +
                         "size " + std::to_string(hsize),
                     dataBase + offset);
            return;
        }

        intervals.push_back(Interval{index, entry.tag, offset, end});
    }

    // Walks `count` NUL-terminated strings and verifies termination inside
    // the data region.
    void validateStringEntry(const std::string& role, const HeaderInfo& header,
                             std::size_t index, const IndexEntryInfo& entry,
                             std::vector<Interval>& intervals) {
        const std::string label = tagLabel(role, entry.tag);
        const std::uint64_t hsize = header.hsize;
        const std::uint64_t recordOffset =
            header.introOffset + kHeaderIntroSize +
            static_cast<std::uint64_t>(index) * kIndexEntrySize;

        if (entry.type == kTypeString && entry.count != 1) {
            addError(Code::StringCountMismatch, role, label,
                     "STRING scalar must have count=1, got " +
                         std::to_string(entry.count),
                     recordOffset + 12);
        }
        if (entry.offset < 0) {
            addError(Code::NegativeDataOffset, role, label,
                     "string tag has signed negative data offset " +
                         std::to_string(entry.offset),
                     recordOffset + 8);
            return;
        }

        std::uint64_t position = static_cast<std::uint64_t>(entry.offset);
        if (position >= hsize) {
            addError(Code::StringUnterminated, role, label,
                     "string data offset " + std::to_string(position) +
                         " is outside data region (hsize=" +
                         std::to_string(hsize) + ")",
                     header.dataOffset + position);
            return;
        }

        const std::uint64_t start = position;
        bool terminated = true;
        for (std::uint32_t k = 0; k < entry.count; ++k) {
            const std::uint8_t* searchStart =
                image_.data + header.dataOffset + position;
            const std::size_t available =
                static_cast<std::size_t>(hsize - position);
            const void* nul = std::memchr(searchStart, 0, available);
            if (nul == nullptr) {
                addError(Code::StringUnterminated, role, label,
                         "string entry " + std::to_string(k) + " of tag " +
                             std::to_string(entry.tag) + " is not NUL-"
                             "terminated within the data region",
                         header.dataOffset + position);
                terminated = false;
                position = hsize;
                break;
            }
            const auto* nulByte = static_cast<const std::uint8_t*>(nul);
            position += static_cast<std::uint64_t>(nulByte - searchStart) + 1u;
        }

        if (terminated && position > start && position <= hsize) {
            intervals.push_back(Interval{index, entry.tag, start, position});
        } else if (!terminated) {
            // Conservative claim: the entry reaches the data-region boundary.
            intervals.push_back(Interval{index, entry.tag, start, hsize});
        }
    }

    // Immutable region validation.  The outer index entry (tag 62/63, BIN,
    // count 16) points at a 16-byte trailer record inside the data region;
    // that trailer is itself an index-record-shaped structure whose signed
    // offset encodes -ril*16.
    std::optional<Interval> validateRegion(const std::string& role,
                                            std::uint32_t regionTag,
                                            const std::string& regionLabel,
                                            const HeaderInfo& header,
                                            std::size_t index,
                                            const IndexEntryInfo& entry) {
        const std::uint64_t hsize = header.hsize;
        const std::uint64_t recordOffset =
            header.introOffset + kHeaderIntroSize +
            static_cast<std::uint64_t>(index) * kIndexEntrySize;

        if (entry.type != kTypeBin) {
            addError(Code::RegionTrailerBadType, role, regionLabel,
                     "region index entry must have type BIN(7), got " +
                         std::to_string(entry.type),
                     recordOffset + 4);
            return std::nullopt;
        }
        if (entry.count != kRegionTrailerSize) {
            addError(Code::RegionTrailerBadLength, role, regionLabel,
                     "region index entry count must be 16, got " +
                         std::to_string(entry.count),
                     recordOffset + 12);
            return std::nullopt;
        }
        if (entry.offset < 0) {
            addError(Code::RegionTrailerOutOfBounds, role, regionLabel,
                     "region trailer pointer offset " +
                         std::to_string(entry.offset) +
                         " must be a non-negative data-region offset",
                     recordOffset + 8);
            return std::nullopt;
        }

        const std::uint64_t trailerOffset =
            static_cast<std::uint64_t>(entry.offset);
        std::uint64_t trailerEnd = 0;
        if (__builtin_add_overflow(trailerOffset, kRegionTrailerSize,
                                   &trailerEnd) ||
            trailerEnd > hsize) {
            addError(Code::RegionTrailerOutOfBounds, role, regionLabel,
                     "16-byte region trailer at data offset " +
                         std::to_string(trailerOffset) +
                         " exceeds data region of size " +
                         std::to_string(hsize),
                     header.dataOffset + trailerOffset);
            return std::nullopt;
        }

        const std::uint8_t* trailer =
            image_.data + header.dataOffset + trailerOffset;
        const std::uint32_t trailerTag = readBe32(trailer);
        const std::uint32_t trailerType = readBe32(trailer + 4);
        const std::int32_t trailerSignedOffset = readBe32Signed(trailer + 8);
        const std::uint32_t trailerCount = readBe32(trailer + 12);

        if (trailerTag != regionTag) {
            addError(Code::RegionTrailerBadTag, role, regionLabel,
                     "region trailer tag field " +
                         std::to_string(trailerTag) + " must equal " +
                         std::to_string(regionTag),
                     header.dataOffset + trailerOffset);
        }
        if (trailerType != kTypeBin) {
            addError(Code::RegionTrailerBadType, role, regionLabel,
                     "region trailer record must have type BIN(7), got " +
                         std::to_string(trailerType),
                     header.dataOffset + trailerOffset + 4);
        }
        if (trailerCount != kRegionTrailerSize) {
            addError(Code::RegionTrailerBadLength, role, regionLabel,
                     "region trailer record count must be 16, got " +
                         std::to_string(trailerCount),
                     header.dataOffset + trailerOffset + 12);
        }

        if (trailerSignedOffset >= 0) {
            addError(Code::RegionTrailerBadOffset, role, regionLabel,
                     "region trailer offset must be a negative value "
                         "-ril*16, got " +
                         std::to_string(trailerSignedOffset),
                     header.dataOffset + trailerOffset + 8);
        } else {
            const std::int64_t magnitude =
                -static_cast<std::int64_t>(trailerSignedOffset);
            if (magnitude % static_cast<std::int64_t>(kIndexEntrySize) != 0) {
                addError(Code::RegionTrailerBadOffset, role, regionLabel,
                         "region trailer offset " +
                             std::to_string(trailerSignedOffset) +
                             " is not an exact multiple of -16",
                         header.dataOffset + trailerOffset + 8);
            } else {
                const std::uint64_t ril =
                    static_cast<std::uint64_t>(magnitude /
                                                kIndexEntrySize);
                if (ril < 1 || ril > header.nindex) {
                    addError(Code::RegionRilOutOfRange, role, regionLabel,
                             "region length ril=" + std::to_string(ril) +
                                 " is outside [1, nindex=" +
                                 std::to_string(header.nindex) + "]",
                             header.dataOffset + trailerOffset + 8);
                } else if (static_cast<std::uint32_t>(ril) != header.nindex) {
                    add(Code::RegionRilMismatch, Severity::Error, role,
                        regionLabel,
                        "immutable region covers " + std::to_string(ril) +
                            " index entries but the header declares " +
                            std::to_string(header.nindex) +
                            "; the extra " +
                            std::to_string(header.nindex -
                                           static_cast<std::uint32_t>(ril)) +
                            " index record(s) are outside the signed region "
                            "(unsigned/smuggled tags)",
                        header.dataOffset + trailerOffset + 8);
                }
            }
        }

        return Interval{index, entry.tag, trailerOffset, trailerEnd};
    }

    // Pairwise-overlap detection via a start-sorted sweep.  If any interval
    // starts before the maximum end seen so far, it overlaps that owner.
    void detectOverlaps(const std::string& role, const HeaderInfo& header,
                        std::vector<Interval>& intervals) {
        if (intervals.size() < 2) {
            return;
        }
        std::sort(intervals.begin(), intervals.end(),
                  [](const Interval& a, const Interval& b) {
                      if (a.lo != b.lo) {
                          return a.lo < b.lo;
                      }
                      return a.hi < b.hi;
                  });

        std::uint64_t maxEnd = 0;
        std::size_t maxEndEntry = 0;
        bool have = false;
        for (const Interval& current : intervals) {
            if (have && current.lo < maxEnd) {
                const IndexEntryInfo& owner = header.entries[maxEndEntry];
                const IndexEntryInfo& other =
                    header.entries[current.entryIndex];
                addError(Code::DataRangeOverlap, role,
                         tagLabel(role, owner.tag) + " / " +
                             tagLabel(role, other.tag),
                         "valid data intervals overlap between tag " +
                             std::to_string(owner.tag) +
                             " (declared offset=" +
                             std::to_string(owner.offset) +
                             ", count=" + std::to_string(owner.count) +
                             ") and tag " + std::to_string(other.tag) +
                             " (interval [" +
                             std::to_string(current.lo) + ", " +
                             std::to_string(current.hi) + "))",
                         header.dataOffset + current.lo);
            }
            if (!have || current.hi > maxEnd) {
                maxEnd = current.hi;
                maxEndEntry = current.entryIndex;
                have = true;
            }
        }
    }

    // --------------------------------------------------------------- Crypto

    const IndexEntryInfo* findEntry(const HeaderInfo& header,
                                    std::uint32_t tag) const {
        for (const IndexEntryInfo& entry : header.entries) {
            if (entry.tag == tag) {
                return &entry;
            }
        }
        return nullptr;
    }

    // Reads one NUL-terminated string described by a STRING entry.
    bool readCString(const HeaderInfo& header, const IndexEntryInfo& entry,
                     std::string& value) const {
        if (entry.type != kTypeString || entry.offset < 0) {
            return false;
        }
        const auto offset = static_cast<std::uint64_t>(entry.offset);
        if (offset >= header.hsize) {
            return false;
        }
        const std::uint8_t* start = image_.data + header.dataOffset + offset;
        const std::size_t available =
            static_cast<std::size_t>(header.hsize - offset);
        const void* nul = std::memchr(start, 0, available);
        if (nul == nullptr) {
            return false;
        }
        const auto* end = static_cast<const std::uint8_t*>(nul);
        value.assign(reinterpret_cast<const char*>(start),
                     static_cast<std::size_t>(end - start));
        return true;
    }

    std::vector<std::string> readStringArray(const HeaderInfo& header,
                                             const IndexEntryInfo& entry) const {
        std::vector<std::string> result;
        if (!isStringType(entry.type) || entry.offset < 0) {
            return result;
        }
        std::uint64_t position = static_cast<std::uint64_t>(entry.offset);
        for (std::uint32_t k = 0; k < entry.count; ++k) {
            if (position >= header.hsize) {
                break;
            }
            const std::uint8_t* start = image_.data + header.dataOffset + position;
            const std::size_t available =
                static_cast<std::size_t>(header.hsize - position);
            const void* nul = std::memchr(start, 0, available);
            if (nul == nullptr) {
                result.emplace_back(reinterpret_cast<const char*>(start),
                                     available);
                break;
            }
            const auto* end = static_cast<const std::uint8_t*>(nul);
            result.emplace_back(reinterpret_cast<const char*>(start),
                                static_cast<std::size_t>(end - start));
            position += static_cast<std::uint64_t>(end - start) + 1u;
        }
        return result;
    }

    bool readUintElement(const HeaderInfo& header,
                         const IndexEntryInfo& entry, std::uint32_t index,
                         std::uint64_t& value) const {
        const std::uint32_t elem = elementSize(entry.type);
        if (elem == 0 || entry.offset < 0 || index >= entry.count) {
            return false;
        }
        const std::uint64_t position =
            static_cast<std::uint64_t>(entry.offset) +
            static_cast<std::uint64_t>(index) * elem;
        if (position + elem > header.hsize) {
            return false;
        }
        const std::uint8_t* p = image_.data + header.dataOffset + position;
        switch (elem) {
        case 1: value = p[0]; return true;
        case 2: value = readBe16(p); return true;
        case 4: value = readBe32(p); return true;
        case 8: value = readBe64(p); return true;
        default: return false;
        }
    }

    // Number of elements of an integer entry whose complete byte range is
    // inside the data region.  Cross-table loops must iterate this bound
    // rather than the attacker-controlled declared count.
    std::uint32_t readableElementCount(const HeaderInfo& header,
                                       const IndexEntryInfo& entry) const {
        const std::uint32_t elem = elementSize(entry.type);
        if (elem == 0 || entry.offset < 0 ||
            static_cast<std::uint64_t>(entry.offset) >= header.hsize) {
            return 0;
        }
        const std::uint64_t available =
            header.hsize - static_cast<std::uint64_t>(entry.offset);
        const std::uint64_t fit = available / elem;
        return static_cast<std::uint32_t>(
            std::min<std::uint64_t>(entry.count, fit));
    }

    void checkSha256(const HeaderInfo& signature, const HeaderInfo& main) {
        const IndexEntryInfo* digestEntry = findEntry(signature, kSigTagSha256);
        if (digestEntry == nullptr) {
            addError(Code::Sha256Missing, "signature",
                     tagLabel("signature", kSigTagSha256),
                     "signature header does not contain RPMSIGTAG_SHA256",
                     signature.introOffset);
            return;
        }

        std::string expected;
        if (!readCString(signature, *digestEntry, expected) ||
            digestEntry->type != kTypeString) {
            addError(Code::Sha256Malformed, "signature",
                     tagLabel("signature", kSigTagSha256),
                     "RPMSIGTAG_SHA256 must be a NUL-terminated STRING",
                     signature.dataOffset +
                         (digestEntry->offset >= 0
                              ? static_cast<std::uint64_t>(digestEntry->offset)
                              : 0));
            return;
        }
        result_.sha256ExpectedHex = expected;
        if (!isHex64(expected)) {
            addError(Code::Sha256Malformed, "signature",
                     tagLabel("signature", kSigTagSha256),
                     "RPMSIGTAG_SHA256 must be exactly 64 lowercase/uppercase "
                     "hexadecimal characters",
                     signature.dataOffset +
                         static_cast<std::uint64_t>(digestEntry->offset));
            return;
        }

        const std::uint8_t* mainBytes = image_.data + main.introOffset;
        const std::size_t mainLength = main.headerEnd - main.introOffset;
        const std::string computed = sha256Hex(mainBytes, mainLength);
        result_.sha256ComputedHex = computed;

        if (toLowerAscii(expected) != computed) {
            add(Code::Sha256Mismatch, Severity::Critical, "signature",
                tagLabel("signature", kSigTagSha256),
                "SHA-256 digest does not match the Main Header byte stream: "
                "stored=" + expected + " computed=" + computed,
                main.introOffset);
        } else {
            result_.sha256Verified = true;
        }
    }

    void checkSignatureSizes(const HeaderInfo& signature) {
        checkOneSizeTag(signature, kSigTagSize, Code::SignatureSizeMismatch,
                         "RPMSIGTAG_SIZE");
        checkOneSizeTag(signature, kSigTagPayloadSize,
                        Code::PayloadSizeMismatch, "RPMSIGTAG_PAYLOADSIZE");
    }

    void checkOneSizeTag(const HeaderInfo& signature, std::uint32_t tag,
                         Code code, const char* label) {
        const IndexEntryInfo* entry = findEntry(signature, tag);
        if (entry == nullptr) {
            return;  // Optional signature tags; only enforce when present.
        }
        std::uint64_t value = 0;
        if (!readUintElement(signature, *entry, 0, value)) {
            addError(Code::DataRangeOutOfBounds, "signature",
                     tagLabel("signature", tag),
                     std::string(label) +
                         " value is not readable inside the data region",
                     signature.dataOffset);
            return;
        }
        if (value != result_.payloadSize) {
            addError(code, "signature", tagLabel("signature", tag),
                     std::string(label) + " value " + std::to_string(value) +
                         " does not match the " +
                         std::to_string(result_.payloadSize) +
                         " remaining payload bytes after the Main Header",
                     signature.dataOffset +
                         (entry->offset >= 0
                              ? static_cast<std::uint64_t>(entry->offset)
                              : 0));
        }
    }

    // ------------------------------------------------------------- File table

    void checkFileTable(const HeaderInfo& main) {
        const IndexEntryInfo* dirIndexes = findEntry(main, kTagDirIndexes);
        const IndexEntryInfo* baseNames = findEntry(main, kTagBaseNames);
        const IndexEntryInfo* dirNames = findEntry(main, kTagDirNames);
        const IndexEntryInfo* longSizes = findEntry(main, kTagLongFileSizes);
        const IndexEntryInfo* fileSizes = findEntry(main, kTagFileSizes);
        const IndexEntryInfo* fileModes = findEntry(main, kTagFileModes);
        const IndexEntryInfo* sizeTable =
            longSizes != nullptr ? longSizes : fileSizes;

        const bool anyFileTag = dirIndexes != nullptr || baseNames != nullptr ||
                                dirNames != nullptr || sizeTable != nullptr ||
                                fileModes != nullptr;
        if (!anyFileTag) {
            return;  // Package without a file table: nothing cross-checkable.
        }

        if (dirIndexes == nullptr) {
            addError(Code::FileTableCountMismatch, "main",
                      tagLabel("main", kTagDirIndexes),
                      "file table requires RPMTAG_DIRINDEXES(1116)",
                      main.introOffset);
            return;
        }

        const std::uint32_t fileCount = dirIndexes->count;
        const std::vector<std::string> baseStrings =
            baseNames != nullptr ? readStringArray(main, *baseNames)
                                 : std::vector<std::string>{};
        const std::vector<std::string> dirStrings =
            dirNames != nullptr ? readStringArray(main, *dirNames)
                                : std::vector<std::string>{};

        if (baseNames == nullptr || baseNames->count != fileCount) {
            addError(Code::FileTableCountMismatch, "main",
                     tagLabel("main", kTagBaseNames),
                     "RPMTAG_BASENAMES count must equal DIRINDEXES count (" +
                         std::to_string(fileCount) + "), got " +
                         std::to_string(baseNames == nullptr ? 0
                                                             : baseNames->count),
                     main.dataOffset);
        }
        if (dirNames == nullptr || dirNames->count != fileCount) {
            addError(Code::FileTableCountMismatch, "main",
                     tagLabel("main", kTagDirNames),
                     "RPMTAG_DIRNAMES count must equal DIRINDEXES count (" +
                         std::to_string(fileCount) + "), got " +
                         std::to_string(dirNames == nullptr ? 0
                                                             : dirNames->count),
                     main.dataOffset);
        }
        if (sizeTable == nullptr || sizeTable->count != fileCount) {
            addError(Code::FileTableCountMismatch, "main",
                     tagLabel("main", sizeTable != nullptr ? sizeTable->tag
                                                           : kTagFileSizes),
                     "RPMTAG_FILESIZES/RPMTAG_LONGFILESIZES count must equal "
                     "DIRINDEXES count (" + std::to_string(fileCount) + "), got " +
                         std::to_string(sizeTable == nullptr ? 0
                                                             : sizeTable->count),
                     main.dataOffset);
        }
        if (fileModes != nullptr && fileModes->count != fileCount) {
            addError(Code::FileModeCountMismatch, "main",
                     tagLabel("main", kTagFileModes),
                     "RPMTAG_FILEMODES count must equal DIRINDEXES count (" +
                         std::to_string(fileCount) + "), got " +
                         std::to_string(fileModes->count),
                     main.dataOffset);
        }

        // The row walk is bounded by the DIRINDEXES bytes actually present in
        // the data region; a declared count larger than the readable span is
        // already reported as DataRangeOutOfBounds/CountMismatch.
        const std::uint32_t rowCount = readableElementCount(main, *dirIndexes);

        std::unordered_set<std::string> seenPaths;
        seenPaths.reserve(rowCount);
        std::vector<FilePathInfo> files;
        files.reserve(rowCount);

        std::uint64_t totalSize = 0;
        bool sizeOverflow = false;

        for (std::uint32_t i = 0; i < rowCount; ++i) {
            std::uint64_t dirIndexValue = 0;
            readUintElement(main, *dirIndexes, i, dirIndexValue);
            const std::uint32_t dirIndex =
                static_cast<std::uint32_t>(dirIndexValue);

            std::uint64_t fileSize = 0;
            if (sizeTable != nullptr) {
                readUintElement(main, *sizeTable, i, fileSize);
            }
            std::uint64_t newTotal = 0;
            if (__builtin_add_overflow(totalSize, fileSize, &newTotal)) {
                if (!sizeOverflow) {
                    addError(Code::FileSizeOverflow, "file-table",
                             tagLabel("main", sizeTable != nullptr
                                                 ? sizeTable->tag
                                                 : kTagFileSizes),
                             "accumulated file sizes overflow 64 bits at file "
                             "index " + std::to_string(i),
                             main.dataOffset);
                }
                sizeOverflow = true;
                totalSize = UINT64_MAX;
            } else {
                totalSize = newTotal;
            }

            std::uint64_t modeValue = 0;
            std::uint16_t mode = 0;
            if (fileModes != nullptr &&
                readUintElement(main, *fileModes, i, modeValue)) {
                mode = static_cast<std::uint16_t>(modeValue & 0xffffu);
            }

            FilePathInfo info;
            info.tableIndex = i;
            info.dirIndex = dirIndex;
            info.size = fileSize;
            info.mode = mode;
            if (baseNames != nullptr && i < baseStrings.size()) {
                info.baseName = baseStrings[i];
            }

            const std::uint32_t dirCount =
                dirNames != nullptr ? dirNames->count : 0;
            if (dirIndex >= dirCount) {
                addError(Code::DirIndexOutOfRange, "file-table",
                         tagLabel("main", kTagDirIndexes),
                         "DIRINDEXES[" + std::to_string(i) + "]=" +
                             std::to_string(dirIndex) +
                             " is out of range for DIRNAMES length " +
                             std::to_string(dirCount),
                         main.dataOffset +
                             static_cast<std::uint64_t>(dirIndexes->offset >= 0
                                                           ? dirIndexes->offset
                                                           : 0) +
                             static_cast<std::uint64_t>(i) * 4u);
                info.path = info.baseName;
                files.push_back(info);
                continue;
            }

            info.dirName = dirIndex < dirStrings.size() ? dirStrings[dirIndex]
                                                        : std::string{};
            info.path = info.dirName + info.baseName;

            if (info.baseName.empty()) {
                addError(Code::EmptyBasename, "file-table",
                         tagLabel("main", kTagBaseNames),
                         "BASENAMES[" + std::to_string(i) +
                             "] is an empty file name",
                         main.dataOffset);
            }
            if (info.path.empty() || info.path.front() != '/') {
                addError(Code::PathNotAbsolute, "file-table",
                         tagLabel("main", kTagDirNames) + "/" +
                             tagLabel("main", kTagBaseNames),
                         "target path \"" + info.path +
                             "\" is not an absolute path (must start with '/')",
                         main.dataOffset);
            }
            if (containsParentComponent(info.path)) {
                addError(Code::PathTraversal, "file-table",
                         tagLabel("main", kTagDirNames) + "/" +
                             tagLabel("main", kTagBaseNames),
                         "target path \"" + info.path +
                             "\" contains a \"..\" traversal component",
                         main.dataOffset);
            }
            if (!seenPaths.insert(info.path).second) {
                addError(Code::DuplicatePath, "file-table",
                         tagLabel("main", kTagBaseNames),
                         "duplicate target path \"" + info.path +
                             "\" appears more than once in the file table",
                         main.dataOffset);
            }

            files.push_back(info);
        }

        result_.files = std::move(files);
        result_.totalFileSize = totalSize;
        result_.fileSizeOverflow = sizeOverflow;
    }
};

std::string jsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char c : value) {
        const auto uc = static_cast<unsigned char>(c);
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (uc < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", uc);
                out += buffer;
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    return out;
}

void appendQuoted(std::string& out, const std::string& value) {
    out.push_back('"');
    out += jsonEscape(value);
    out.push_back('"');
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------

bool ScanResult::has(Code code) const { return find(code) != nullptr; }

const Finding* ScanResult::find(Code code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

std::vector<const Finding*> ScanResult::findAll(Code code) const {
    std::vector<const Finding*> matches;
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            matches.push_back(&finding);
        }
    }
    return matches;
}

std::size_t ScanResult::rejectionCount() const {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity >= Severity::Error) {
            ++count;
        }
    }
    return count;
}

ScanResult scanRpm(const std::uint8_t* data, std::size_t size) {
    Scanner scanner(data, size);
    return scanner.run();
}

ScanResult scanRpm(const std::vector<std::uint8_t>& bytes) {
    return scanRpm(bytes.empty() ? nullptr : bytes.data(), bytes.size());
}

ScanResult scanRpmFile(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) {
        ScanResult result;
        result.accepted = false;
        result.findings.push_back(Finding{
            Code::FileReadError, Severity::Critical, "io", path,
            "cannot open RPM file for reading: " + path, 0});
        return result;
    }

    std::vector<std::uint8_t> bytes(
        (std::istreambuf_iterator<char>(stream)),
        std::istreambuf_iterator<char>());
    if (stream.bad()) {
        ScanResult result;
        result.accepted = false;
        result.findings.push_back(Finding{
            Code::FileReadError, Severity::Critical, "io", path,
            "I/O error while reading RPM file: " + path, 0});
        return result;
    }
    return scanRpm(bytes);
}

const char* codeName(Code code) {
    switch (code) {
    case Code::None: return "None";
    case Code::FileTooShort: return "FileTooShort";
    case Code::LeadMagic: return "LeadMagic";
    case Code::LeadVersion: return "LeadVersion";
    case Code::LeadType: return "LeadType";
    case Code::LeadSignatureType: return "LeadSignatureType";
    case Code::LeadNameNul: return "LeadNameNul";
    case Code::HeaderMagic: return "HeaderMagic";
    case Code::HeaderReserved: return "HeaderReserved";
    case Code::HeaderTruncated: return "HeaderTruncated";
    case Code::HeaderSpanOverflow: return "HeaderSpanOverflow";
    case Code::UnknownTagType: return "UnknownTagType";
    case Code::NegativeDataOffset: return "NegativeDataOffset";
    case Code::DataRangeOutOfBounds: return "DataRangeOutOfBounds";
    case Code::CountOverflow: return "CountOverflow";
    case Code::MisalignedInteger: return "MisalignedInteger";
    case Code::DataRangeOverlap: return "DataRangeOverlap";
    case Code::StringUnterminated: return "StringUnterminated";
    case Code::StringCountMismatch: return "StringCountMismatch";
    case Code::DuplicateTag: return "DuplicateTag";
    case Code::RegionTagMissing: return "RegionTagMissing";
    case Code::RegionTrailerOutOfBounds: return "RegionTrailerOutOfBounds";
    case Code::RegionTrailerBadTag: return "RegionTrailerBadTag";
    case Code::RegionTrailerBadType: return "RegionTrailerBadType";
    case Code::RegionTrailerBadLength: return "RegionTrailerBadLength";
    case Code::RegionTrailerBadOffset: return "RegionTrailerBadOffset";
    case Code::RegionRilOutOfRange: return "RegionRilOutOfRange";
    case Code::RegionRilMismatch: return "RegionRilMismatch";
    case Code::Sha256Missing: return "Sha256Missing";
    case Code::Sha256Malformed: return "Sha256Malformed";
    case Code::Sha256Mismatch: return "Sha256Mismatch";
    case Code::FileTableCountMismatch: return "FileTableCountMismatch";
    case Code::FileModeCountMismatch: return "FileModeCountMismatch";
    case Code::DirIndexOutOfRange: return "DirIndexOutOfRange";
    case Code::PathTraversal: return "PathTraversal";
    case Code::EmptyBasename: return "EmptyBasename";
    case Code::DuplicatePath: return "DuplicatePath";
    case Code::PathNotAbsolute: return "PathNotAbsolute";
    case Code::SignatureSizeMismatch: return "SignatureSizeMismatch";
    case Code::PayloadSizeMismatch: return "PayloadSizeMismatch";
    case Code::FileSizeOverflow: return "FileSizeOverflow";
    case Code::FileReadError: return "FileReadError";
    case Code::InternalError: return "InternalError";
    }
    return "UnknownCode";
}

const char* severityName(Severity severity) {
    switch (severity) {
    case Severity::Info: return "info";
    case Severity::Warning: return "warning";
    case Severity::Error: return "error";
    case Severity::Critical: return "critical";
    }
    return "unknown";
}

std::string toJson(const ScanResult& result) {
    std::string json;
    json.reserve(512);
    json += '{';
    json += "\"accepted\":";
    json += result.accepted ? "true" : "false";
    json += ",\"fileSize\":" + std::to_string(result.fileSize);
    json += ",\"signatureOffset\":" + std::to_string(result.signatureOffset);
    json += ",\"signatureHeaderEnd\":" + std::to_string(result.signatureHeaderEnd);
    json += ",\"mainOffset\":" + std::to_string(result.mainOffset);
    json += ",\"mainHeaderEnd\":" + std::to_string(result.mainHeaderEnd);
    json += ",\"payloadOffset\":" + std::to_string(result.payloadOffset);
    json += ",\"payloadSize\":" + std::to_string(result.payloadSize);
    json += ",\"sha256Verified\":";
    json += result.sha256Verified ? "true" : "false";
    json += ",\"sha256Expected\":";
    appendQuoted(json, result.sha256ExpectedHex);
    json += ",\"sha256Computed\":";
    appendQuoted(json, result.sha256ComputedHex);
    json += ",\"totalFileSize\":" + std::to_string(result.totalFileSize);
    json += ",\"fileSizeOverflow\":";
    json += result.fileSizeOverflow ? "true" : "false";

    json += ",\"findings\":[";
    for (std::size_t i = 0; i < result.findings.size(); ++i) {
        const Finding& f = result.findings[i];
        if (i != 0) {
            json.push_back(',');
        }
        json += '{';
        json += "\"code\":";
        appendQuoted(json, codeName(f.code));
        json += ",\"severity\":";
        appendQuoted(json, severityName(f.severity));
        json += ",\"section\":";
        appendQuoted(json, f.section);
        json += ",\"tag\":";
        appendQuoted(json, f.tag);
        json += ",\"message\":";
        appendQuoted(json, f.message);
        json += ",\"fileOffset\":" + std::to_string(f.fileOffset);
        json += '}';
    }
    json += ']';

    json += ",\"files\":[";
    for (std::size_t i = 0; i < result.files.size(); ++i) {
        const FilePathInfo& file = result.files[i];
        if (i != 0) {
            json.push_back(',');
        }
        json += '{';
        json += "\"path\":";
        appendQuoted(json, file.path);
        json += ",\"dirIndex\":" + std::to_string(file.dirIndex);
        json += ",\"size\":" + std::to_string(file.size);
        json += ",\"mode\":" + std::to_string(file.mode);
        json += '}';
    }
    json += ']';
    json += '}';
    return json;
}

const char* version() { return "1.0.0"; }

}  // namespace rpmscan
