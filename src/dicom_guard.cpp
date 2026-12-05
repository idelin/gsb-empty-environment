#include "dicom_guard/dicom_guard.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <map>
#include <sstream>
#include <utility>

namespace dicom_guard {

namespace {

using Byte = std::uint8_t;

enum class Endian { Little, Big };

constexpr std::uint16_t tagGroup(std::uint32_t tag) {
    return static_cast<std::uint16_t>(tag >> 16);
}

constexpr std::uint16_t tagElement(std::uint32_t tag) {
    return static_cast<std::uint16_t>(tag & 0xFFFFu);
}

std::uint16_t loadU16(const Byte* p, Endian endian) {
    if (endian == Endian::Big) {
        return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
    }
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[1]) << 8) | p[0]);
}

std::uint32_t loadU32(const Byte* p, Endian endian) {
    if (endian == Endian::Big) {
        return (static_cast<std::uint32_t>(p[0]) << 24) |
               (static_cast<std::uint32_t>(p[1]) << 16) |
               (static_cast<std::uint32_t>(p[2]) << 8) |
               static_cast<std::uint32_t>(p[3]);
    }
    return (static_cast<std::uint32_t>(p[3]) << 24) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           static_cast<std::uint32_t>(p[0]);
}

std::uint32_t loadTag(const Byte* p, Endian endian) {
    return (static_cast<std::uint32_t>(loadU16(p, endian)) << 16) |
           static_cast<std::uint32_t>(loadU16(p + 2, endian));
}

bool inRange(const std::vector<Byte>& buffer, std::size_t offset, std::size_t length) {
    return offset <= buffer.size() && length <= buffer.size() - offset;
}

std::string decodePaddedString(const std::vector<Byte>& buffer, std::size_t offset,
                               std::size_t length) {
    if (length == 0 || offset >= buffer.size()) {
        return {};
    }
    length = std::min(length, buffer.size() - offset);
    std::string value(reinterpret_cast<const char*>(buffer.data() + offset), length);
    while (!value.empty() && (value.back() == '\0' || value.back() == ' ' ||
                              value.back() == '\r' || value.back() == '\n')) {
        value.pop_back();
    }
    return value;
}

bool isLongVr(const std::string& vr) {
    static const char* const kLongVrs[] = {
        "OB", "OD", "OF", "OL", "OV", "OW", "SQ", "SV", "UC", "UN", "UR", "UT", "UV"};
    return std::find(std::begin(kLongVrs), std::end(kLongVrs), vr) !=
           std::end(kLongVrs);
}

bool isKnownVr(const std::string& vr) {
    static const char* const kShortVrs[] = {
        "AE", "AS", "AT", "CS", "DA", "DS", "DT", "FL", "FD", "IS", "LO",
        "LT", "PN", "SH", "SL", "SS", "TM", "UI", "UL", "US"};
    return std::find(std::begin(kShortVrs), std::end(kShortVrs), vr) !=
               std::end(kShortVrs) ||
           isLongVr(vr);
}

struct TransferSyntaxEntry {
    const char* uid;
    const char* name;
    bool explicitVr;
    bool bigEndian;
    bool encapsulated;
    bool deflated;
};

TransferSyntaxInfo resolveTransferSyntax(const std::string& uid) {
    static const std::array<TransferSyntaxEntry, 7> kExact = {{
        {"1.2.840.10008.1.2", "Implicit VR Little Endian", false, false, false, false},
        {"1.2.840.10008.1.2.1", "Explicit VR Little Endian", true, false, false, false},
        {"1.2.840.10008.1.2.2", "Explicit VR Big Endian", true, true, false, false},
        {"1.2.840.10008.1.2.1.99", "Deflated Explicit VR Little Endian", true, false, false, true},
        {"1.2.840.10008.1.2.5", "RLE Lossless (Encapsulated)", true, false, true, false},
        {"1.2.840.10008.1.2.6.1", "JPEG-LS Lossless (Encapsulated)", true, false, true, false},
        {"1.2.840.10008.1.2.6.2", "JPEG-LS Lossy (Encapsulated)", true, false, true, false},
    }};

    for (const TransferSyntaxEntry& entry : kExact) {
        if (uid == entry.uid) {
            TransferSyntaxInfo info;
            info.uid = uid;
            info.name = entry.name;
            info.explicitVr = entry.explicitVr;
            info.bigEndian = entry.bigEndian;
            info.encapsulated = entry.encapsulated;
            info.deflated = entry.deflated;
            info.recognized = true;
            return info;
        }
    }

    static const std::string kEncapsulatedPrefix = "1.2.840.10008.1.2.4.";
    if (uid.rfind(kEncapsulatedPrefix, 0) == 0) {
        TransferSyntaxInfo info;
        info.uid = uid;
        info.name = "Encapsulated Explicit VR Little Endian (JPEG/JP2 family)";
        info.explicitVr = true;
        info.bigEndian = false;
        info.encapsulated = true;
        info.recognized = true;
        return info;
    }

    TransferSyntaxInfo fallback;
    fallback.uid = uid;
    fallback.name = "Unknown transfer syntax (defaulting to Explicit VR Little Endian)";
    fallback.explicitVr = true;
    fallback.recognized = false;
    return fallback;
}

std::string hexU32(std::uint32_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << std::setw(8) << std::setfill('0') << value;
    return out.str();
}

std::string tagText(std::uint16_t group, std::uint16_t element) {
    std::ostringstream out;
    out << "(" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << group
        << "," << std::setw(4) << element << ")";
    return out.str();
}

struct ElementHeader {
    std::uint32_t tag = 0;
    std::string vr;
    std::size_t headerSize = 0;
    std::uint32_t length = 0;
    bool reservedNonZero = false;
    bool vrKnown = true;
};

struct FragmentSpan {
    std::size_t tagOffset;
    std::size_t valueOffset;
    std::size_t length;
};

enum class DSResult { Completed, ItemDelimiter, Fatal };

class Scanner {
public:
    Scanner(const std::vector<Byte>& buffer, const Options& options)
        : buffer_(buffer), options_(options) {}

    ScanResult run() {
        if (buffer_.size() < kPart10HeaderSize) {
            addFinding(FindingCode::FileTooShort, Severity::Critical, 0, 0, 0,
                       "buffer is smaller than the 132-byte DICOM Part 10 preamble plus DICM magic");
            result_.completed = false;
            return finalize();
        }

        if (std::memcmp(buffer_.data() + kPreambleSize, "DICM", 4) != 0) {
            addFinding(FindingCode::BadPreambleMagic, Severity::Critical, 0, 0, kPreambleSize,
                       "DICM magic prefix not found at offset 128");
            result_.completed = false;
            return finalize();
        }

        bool preambleZero = true;
        for (std::size_t i = 0; i < kPreambleSize; ++i) {
            if (buffer_[i] != 0) {
                preambleZero = false;
                break;
            }
        }
        if (!preambleZero) {
            addFinding(FindingCode::NonZeroPreamble, Severity::Info, 0, 0, 0,
                       "128-byte preamble contains non-zero bytes");
        }

        parseFileMeta();
        if (aborted_) {
            result_.completed = false;
            return finalize();
        }

        if (!hasTransferSyntax_ || transferSyntaxUid_.empty()) {
            addFinding(FindingCode::MissingTransferSyntaxUid, Severity::High, 2, 0x0010,
                       transferSyntaxOffset_,
                       "File Meta Information does not contain Transfer Syntax UID (0002,0010)");
            result_.transferSyntax = TransferSyntaxInfo{};
            result_.transferSyntax.name =
                "Unspecified transfer syntax (falling back to Explicit VR Little Endian)";
            explicitVr_ = true;
            endian_ = Endian::Little;
        } else {
            result_.transferSyntax = resolveTransferSyntax(transferSyntaxUid_);
            if (!result_.transferSyntax.recognized) {
                addFinding(FindingCode::UnknownTransferSyntaxUid, Severity::Medium, 2, 0x0010,
                           transferSyntaxOffset_,
                           "Unrecognized Transfer Syntax UID " + transferSyntaxUid_ +
                               "; attempting Explicit VR Little Endian decode");
            }
            explicitVr_ = result_.transferSyntax.explicitVr;
            endian_ = result_.transferSyntax.bigEndian ? Endian::Big : Endian::Little;
        }

        if (result_.transferSyntax.deflated) {
            addFinding(FindingCode::UnsupportedTransferSyntax, Severity::High, 2, 0x0010,
                       transferSyntaxOffset_,
                       "Transfer Syntax " + transferSyntaxUid_ +
                           " uses whole-dataset DEFLATE compression; a dependency-free static "
                           "scanner cannot inspect the compressed body and fails closed");
            result_.completed = true;
            return finalize();
        }

        if (metaEnd_ >= buffer_.size()) {
            addFinding(FindingCode::DatasetMissing, Severity::Low, 0, 0, metaEnd_,
                       "File Meta Information is not followed by a Data Set");
            result_.completed = true;
            return finalize();
        }

        std::size_t position = metaEnd_;
        DSResult datasetResult = parseDataset(position, buffer_.size(), 0, false);
        result_.completed = (datasetResult != DSResult::Fatal);
        return finalize();
    }

private:
    const std::vector<Byte>& buffer_;
    Options options_;
    ScanResult result_;
    bool aborted_ = false;
    bool explicitVr_ = true;
    Endian endian_ = Endian::Little;
    std::size_t metaEnd_ = kPart10HeaderSize;
    std::string transferSyntaxUid_;
    std::size_t transferSyntaxOffset_ = 0;
    bool hasTransferSyntax_ = false;
    std::map<std::pair<std::uint16_t, std::uint8_t>, std::string> privateCreators_;

    ScanResult finalize() {
        result_.blocked = std::any_of(
            result_.findings.begin(), result_.findings.end(),
            [](const Finding& finding) { return finding.severity >= Severity::High; });
        return std::move(result_);
    }

    void addFinding(FindingCode code, Severity severity, std::uint16_t group,
                    std::uint16_t element, std::uint64_t offset, const std::string& message) {
        if (result_.findings.size() >= options_.maxFindings) {
            ++result_.suppressedFindings;
            return;
        }
        Finding finding;
        finding.code = code;
        finding.severity = severity;
        finding.group = group;
        finding.element = element;
        finding.offset = offset;
        finding.message = message;
        result_.findings.push_back(std::move(finding));
    }

    void addFinding(FindingCode code, std::uint16_t group, std::uint16_t element,
                    std::uint64_t offset, const std::string& message) {
        addFinding(code, defaultSeverity(code), group, element, offset, message);
    }

    bool readHeader(std::size_t elementOffset, std::size_t end, bool explicitVr, Endian endian,
                    ElementHeader& header) const {
        if (elementOffset > end || end - elementOffset < 4) {
            return false;
        }
        header.tag = loadTag(buffer_.data() + elementOffset, endian);

        if (!explicitVr) {
            if (end - elementOffset < 8) {
                return false;
            }
            header.headerSize = 8;
            header.length = loadU32(buffer_.data() + elementOffset + 4, endian);
            header.vr.clear();
            return true;
        }

        if (end - elementOffset < 8) {
            return false;
        }
        header.vr.assign(reinterpret_cast<const char*>(buffer_.data() + elementOffset + 4), 2);

        if (isLongVr(header.vr)) {
            if (end - elementOffset < 12) {
                return false;
            }
            header.headerSize = 12;
            header.reservedNonZero =
                buffer_[elementOffset + 6] != 0 || buffer_[elementOffset + 7] != 0;
            header.length = loadU32(buffer_.data() + elementOffset + 8, endian);
            return true;
        }

        if (!isKnownVr(header.vr)) {
            header.vrKnown = false;
        }
        header.headerSize = 8;
        header.length = loadU16(buffer_.data() + elementOffset + 6, endian);
        return true;
    }

    void parseFileMeta() {
        std::size_t position = kPart10HeaderSize;
        std::uint32_t previousTag = 0;
        bool haveGroupLength = false;
        std::uint32_t declaredGroupLength = 0;
        std::size_t groupLengthValueEnd = 0;
        std::size_t groupLengthOffset = 0;

        while (position < buffer_.size()) {
            const std::size_t elementOffset = position;
            ElementHeader header;
            if (!readHeader(elementOffset, buffer_.size(), true, Endian::Little, header)) {
                std::uint32_t rawTag = 0;
                if (inRange(buffer_, elementOffset, 4)) {
                    rawTag = loadTag(buffer_.data() + elementOffset, Endian::Little);
                }
                addFinding(FindingCode::TruncatedData, Severity::Critical, tagGroup(rawTag),
                           tagElement(rawTag), elementOffset,
                           "truncated File Meta Information element header");
                aborted_ = true;
                return;
            }

            const std::uint16_t group = tagGroup(header.tag);
            const std::uint16_t element = tagElement(header.tag);

            if (group != 0x0002) {
                metaEnd_ = elementOffset;
                break;
            }

            if (options_.checkTagOrder && previousTag != 0 && header.tag <= previousTag) {
                addFinding(FindingCode::TagOrderViolation, group, element, elementOffset,
                           "File Meta Information tags are not strictly increasing at " +
                               tagText(group, element));
            }
            previousTag = header.tag;

            if (options_.checkReservedBits && header.reservedNonZero) {
                addFinding(FindingCode::VrReservedBitsNonZero, Severity::High, group, element,
                           elementOffset + 6,
                           "long VR " + header.vr +
                               " has non-zero reserved bytes at " + tagText(group, element));
            }

            if (header.length == kUndefinedLength) {
                addFinding(FindingCode::UndefinedLengthNotAllowed, Severity::High, group,
                           element, elementOffset,
                           "undefined length is not permitted in File Meta Information " +
                               tagText(group, element));
                aborted_ = true;
                return;
            }

            if (options_.checkAlignment && (header.length & 1u) != 0) {
                addFinding(FindingCode::OddValueLength, Severity::High, group, element,
                           elementOffset,
                           tagText(group, element) + " has odd value length " +
                               std::to_string(header.length) + "; DICOM values must be even");
            }

            const std::size_t valueStart = elementOffset + header.headerSize;
            const std::uint64_t valueEnd64 =
                static_cast<std::uint64_t>(valueStart) + header.length;
            if (valueEnd64 > buffer_.size()) {
                addFinding(FindingCode::LengthExceedsBuffer, Severity::Critical, group, element,
                           elementOffset,
                           tagText(group, element) + " declares length " +
                               std::to_string(header.length) + " but only " +
                               std::to_string(buffer_.size() - valueStart) +
                               " bytes remain in the buffer");
                aborted_ = true;
                return;
            }
            const std::size_t valueEnd = static_cast<std::size_t>(valueEnd64);

            switch (header.tag) {
                case kMetaGroupLengthTag:
                    haveGroupLength = true;
                    groupLengthOffset = elementOffset;
                    if (header.length >= 4 && inRange(buffer_, valueStart, 4)) {
                        declaredGroupLength = loadU32(buffer_.data() + valueStart, Endian::Little);
                    }
                    groupLengthValueEnd = valueEnd;
                    break;
                case 0x00020002u:
                    result_.sopClassUid =
                        decodePaddedString(buffer_, valueStart, header.length);
                    break;
                case 0x00020003u:
                    result_.sopInstanceUid =
                        decodePaddedString(buffer_, valueStart, header.length);
                    break;
                case kTransferSyntaxUidTag:
                    transferSyntaxUid_ =
                        decodePaddedString(buffer_, valueStart, header.length);
                    hasTransferSyntax_ = true;
                    transferSyntaxOffset_ = elementOffset;
                    break;
                case 0x00020012u:
                    result_.implementationClassUid =
                        decodePaddedString(buffer_, valueStart, header.length);
                    break;
                default:
                    break;
            }

            ++result_.dataElements;
            position = valueEnd;
        }

        metaEnd_ = position;

        if (haveGroupLength) {
            const std::uint64_t actualSpan =
                metaEnd_ >= groupLengthValueEnd ? metaEnd_ - groupLengthValueEnd : 0;
            if (declaredGroupLength != actualSpan) {
                addFinding(FindingCode::MetaGroupLengthMismatch, Severity::High, 2, 0x0000,
                           groupLengthOffset,
                           "File Meta Information Group Length (0002,0000) declares " +
                               std::to_string(declaredGroupLength) +
                               " bytes but the following group 0002 elements span " +
                               std::to_string(actualSpan) + " bytes");
            }
        }
    }

    DSResult parseDataset(std::size_t& position, std::size_t end, int depth,
                          bool acceptItemDelimiter) {
        std::uint32_t previousTag = 0;

        while (position < end) {
            const std::size_t elementOffset = position;

            if (end - elementOffset < 4 || !inRange(buffer_, elementOffset, 4)) {
                addFinding(FindingCode::TruncatedData, Severity::Critical, 0, 0, elementOffset,
                           "truncated data element tag");
                return DSResult::Fatal;
            }

            const std::uint32_t tag = loadTag(buffer_.data() + elementOffset, endian_);
            const std::uint16_t group = tagGroup(tag);
            const std::uint16_t element = tagElement(tag);

            if (tag == kItemDelimTag) {
                if (!acceptItemDelimiter) {
                    addFinding(FindingCode::SequenceStructureInvalid, Severity::High, 0xFFFE,
                               0xE00D, elementOffset,
                               "Item Delimitation Item (FFFE,E00D) encountered outside an "
                               "undefined-length Item");
                    return DSResult::Fatal;
                }
                if (end - elementOffset < 8) {
                    addFinding(FindingCode::TruncatedData, Severity::Critical, 0xFFFE, 0xE00D,
                               elementOffset, "truncated Item Delimitation Item");
                    return DSResult::Fatal;
                }
                const std::uint32_t delimLength =
                    loadU32(buffer_.data() + elementOffset + 4, endian_);
                if (delimLength != 0) {
                    addFinding(FindingCode::DelimiterMalformed, Severity::High, 0xFFFE,
                               0xE00D, elementOffset,
                               "Item Delimitation Item has non-zero length " +
                                   std::to_string(delimLength));
                }
                position = elementOffset + 8;
                return DSResult::ItemDelimiter;
            }

            if (tag == kItemTag || tag == kSeqDelimTag) {
                addFinding(FindingCode::SequenceStructureInvalid, Severity::High, group, element,
                           elementOffset,
                           "structural item/delimiter tag " + tagText(group, element) +
                               " encountered outside a sequence item stream");
                return DSResult::Fatal;
            }

            ElementHeader header;
            if (!readHeader(elementOffset, end, explicitVr_, endian_, header)) {
                addFinding(FindingCode::TruncatedData, Severity::Critical, group, element,
                           elementOffset,
                           "truncated data element header for " + tagText(group, element));
                return DSResult::Fatal;
            }

            if (options_.checkTagOrder && previousTag != 0 && tag <= previousTag) {
                addFinding(FindingCode::TagOrderViolation, Severity::High, group, element,
                           elementOffset,
                           "data element tags are not strictly increasing at " +
                               tagText(group, element) + " (previous " +
                               tagText(tagGroup(previousTag), tagElement(previousTag)) + ")");
            }
            previousTag = tag;

            if (explicitVr_ && !header.vrKnown) {
                addFinding(FindingCode::UnknownVr, Severity::High, group, element,
                           elementOffset + 4,
                           "unknown explicit VR \"" + header.vr + "\" at " +
                               tagText(group, element));
            }

            if (explicitVr_ && options_.checkReservedBits && header.reservedNonZero) {
                addFinding(FindingCode::VrReservedBitsNonZero, Severity::High, group, element,
                           elementOffset + 6,
                           "long VR " + header.vr +
                               " reserved bytes are non-zero at " + tagText(group, element));
            }

            const std::size_t valueStart = elementOffset + header.headerSize;
            const bool undefinedLength = header.length == kUndefinedLength;

            if (!undefinedLength && options_.checkAlignment && (header.length & 1u) != 0) {
                addFinding(FindingCode::OddValueLength, Severity::High, group, element,
                           elementOffset,
                           tagText(group, element) + " has odd value length " +
                               std::to_string(header.length));
            }

            if (!undefinedLength) {
                const std::uint64_t valueEnd64 =
                    static_cast<std::uint64_t>(valueStart) + header.length;
                if (valueEnd64 > end || valueEnd64 > buffer_.size()) {
                    addFinding(FindingCode::LengthExceedsBuffer, Severity::Critical, group,
                               element, elementOffset,
                               tagText(group, element) + " length " +
                                   std::to_string(header.length) +
                                   " exceeds the enclosing buffer window (offset " +
                                   std::to_string(valueStart) + ", window end " +
                                   std::to_string(end) + ")");
                    return DSResult::Fatal;
                }
            }

            const bool pixelEncapsulated =
                tag == kPixelDataTag && undefinedLength;
            const bool explicitSequence = explicitVr_ && header.vr == "SQ";
            bool implicitItemStream = false;
            if (!explicitVr_ && undefinedLength) {
                implicitItemStream = tag != kPixelDataTag;
            } else if (!explicitVr_ && !undefinedLength) {
                implicitItemStream = looksLikeItemStream(valueStart,
                                                         valueStart + header.length);
            }

            if (pixelEncapsulated) {
                std::size_t nextPosition = 0;
                if (!parseEncapsulatedPixelData(valueStart, end, tag, elementOffset,
                                                nextPosition)) {
                    return DSResult::Fatal;
                }
                position = nextPosition;
                ++result_.dataElements;
                continue;
            }

            if (explicitSequence || implicitItemStream) {
                const int sequenceDepth = depth + 1;
                std::size_t nextPosition = 0;
                if (!parseItemSequence(valueStart, header.length, end, sequenceDepth, tag,
                                       elementOffset, nextPosition)) {
                    return DSResult::Fatal;
                }
                position = nextPosition;
                ++result_.dataElements;
                continue;
            }

            if (undefinedLength) {
                if (explicitVr_ && (header.vr == "OB" || header.vr == "OW" ||
                                    header.vr == "UN")) {
                    addFinding(FindingCode::UndefinedLengthNotAllowed, Severity::Medium, group,
                               element, elementOffset,
                               "undefined length on VR " + header.vr +
                                   " outside Pixel Data is interpreted as an item stream");
                    std::size_t nextPosition = 0;
                    if (!parseItemSequence(valueStart, header.length, end, depth + 1, tag,
                                           elementOffset, nextPosition)) {
                        return DSResult::Fatal;
                    }
                    position = nextPosition;
                    ++result_.dataElements;
                    continue;
                }
                addFinding(FindingCode::UndefinedLengthNotAllowed, Severity::High, group,
                           element, elementOffset,
                           "undefined length (FFFFFFFF) is not valid for " +
                               (explicitVr_ ? ("VR " + header.vr) : "implicit VR") + " " +
                               tagText(group, element));
                return DSResult::Fatal;
            }

            if (options_.checkPrivateTags && (group & 0x0001u) != 0) {
                handlePrivateElement(group, element, header, valueStart, elementOffset);
            }

            position = valueStart + header.length;
            ++result_.dataElements;
        }

        return DSResult::Completed;
    }

    bool looksLikeItemStream(std::size_t offset, std::size_t end) const {
        if (end <= offset || end - offset < 8 || !inRange(buffer_, offset, 8)) {
            return false;
        }
        if (loadTag(buffer_.data() + offset, endian_) != kItemTag) {
            return false;
        }
        const std::uint32_t itemLength = loadU32(buffer_.data() + offset + 4, endian_);
        if (itemLength == kUndefinedLength) {
            return true;
        }
        const std::uint64_t valueEnd = static_cast<std::uint64_t>(offset) + 8 + itemLength;
        return valueEnd <= end;
    }

    bool parseItemSequence(std::size_t valueStart, std::uint32_t declaredLength,
                           std::size_t windowEnd, int sequenceDepth, std::uint32_t ownerTag,
                           std::size_t ownerOffset, std::size_t& nextPosition) {
        result_.maxDepthSeen =
            std::max(result_.maxDepthSeen, static_cast<std::size_t>(sequenceDepth));

        if (static_cast<std::size_t>(sequenceDepth) > options_.maxNestingDepth) {
            addFinding(FindingCode::NestingDepthExceeded, Severity::Critical,
                       tagGroup(ownerTag), tagElement(ownerTag), ownerOffset,
                       "sequence nesting depth " + std::to_string(sequenceDepth) +
                           " exceeds safety limit " +
                           std::to_string(options_.maxNestingDepth));
            return false;
        }

        std::size_t sequenceEnd;
        if (declaredLength == kUndefinedLength) {
            sequenceEnd = windowEnd;
        } else {
            const std::uint64_t sequenceEnd64 =
                static_cast<std::uint64_t>(valueStart) + declaredLength;
            if (sequenceEnd64 > windowEnd || sequenceEnd64 > buffer_.size()) {
                addFinding(FindingCode::LengthExceedsBuffer, Severity::Critical,
                           tagGroup(ownerTag), tagElement(ownerTag), ownerOffset,
                           "defined sequence length " + std::to_string(declaredLength) +
                               " exceeds the enclosing buffer window");
                return false;
            }
            sequenceEnd = static_cast<std::size_t>(sequenceEnd64);
        }

        std::size_t position = valueStart;
        bool sawSequenceDelimiter = false;

        while (position < sequenceEnd) {
            if (sequenceEnd - position < 8 || !inRange(buffer_, position, 8)) {
                if (declaredLength == kUndefinedLength) {
                    addFinding(FindingCode::UndefinedSequenceMissingDelimiter,
                               Severity::Critical, tagGroup(ownerTag),
                               tagElement(ownerTag), ownerOffset,
                               "undefined-length sequence is truncated before its "
                               "Sequence Delimitation Item (FFFE,E0DD)");
                } else {
                    addFinding(FindingCode::ItemHeaderTruncated, Severity::Critical, 0xFFFE,
                               0xE000, position,
                               "truncated Item header inside defined-length sequence");
                }
                return false;
            }

            const std::uint32_t itemTag = loadTag(buffer_.data() + position, endian_);
            const std::uint32_t itemLength = loadU32(buffer_.data() + position + 4, endian_);

            if (itemTag == kSeqDelimTag) {
                if (itemLength != 0) {
                    addFinding(FindingCode::DelimiterMalformed, Severity::High, 0xFFFE,
                               0xE0DD, position,
                               "Sequence Delimitation Item has non-zero length " +
                                   std::to_string(itemLength));
                }
                position += 8;
                sawSequenceDelimiter = true;
                break;
            }

            if (itemTag == kItemDelimTag) {
                addFinding(FindingCode::SequenceStructureInvalid, Severity::High, 0xFFFE,
                           0xE00D, position,
                           "Item Delimitation Item appears directly inside a sequence stream");
                return false;
            }

            if (itemTag != kItemTag) {
                addFinding(FindingCode::SequenceStructureInvalid, Severity::High,
                           tagGroup(itemTag), tagElement(itemTag), position,
                           "expected Item tag (FFFE,E000) but found " +
                               tagText(tagGroup(itemTag), tagElement(itemTag)));
                return false;
            }

            ++result_.items;
            if (result_.items > options_.maxItems) {
                addFinding(FindingCode::ItemCountExceeded, Severity::Critical, 0xFFFE, 0xE000,
                           position,
                           "total Item count exceeds safety limit " +
                               std::to_string(options_.maxItems));
                return false;
            }

            const std::size_t itemOffset = position;
            const std::size_t itemValueStart = position + 8;

            if (itemLength != kUndefinedLength && options_.checkAlignment &&
                (itemLength & 1u) != 0) {
                addFinding(FindingCode::ItemOddLength, Severity::High, 0xFFFE, 0xE000,
                           itemOffset,
                           "Item (FFFE,E000) has odd length " + std::to_string(itemLength));
            }

            if (itemLength == kUndefinedLength) {
                std::size_t datasetPosition = itemValueStart;
                const DSResult datasetResult =
                    parseDataset(datasetPosition, sequenceEnd, sequenceDepth, true);
                if (datasetResult == DSResult::Fatal) {
                    return false;
                }
                if (datasetResult == DSResult::Completed) {
                    addFinding(FindingCode::UndefinedItemMissingDelimiter, Severity::Critical,
                               0xFFFE, 0xE000, itemOffset,
                               "undefined-length Item reaches end of enclosing window without "
                               "Item Delimitation Item (FFFE,E00D)");
                    return false;
                }
                position = datasetPosition;
                continue;
            }

            const std::uint64_t itemEnd64 =
                static_cast<std::uint64_t>(itemValueStart) + itemLength;
            if (itemEnd64 > sequenceEnd || itemEnd64 > buffer_.size()) {
                addFinding(FindingCode::ItemLengthExceedsBuffer, Severity::Critical, 0xFFFE,
                           0xE000, itemOffset,
                           "Item length " + std::to_string(itemLength) +
                               " exceeds the enclosing sequence window");
                return false;
            }
            const std::size_t itemEnd = static_cast<std::size_t>(itemEnd64);

            std::size_t datasetPosition = itemValueStart;
            const DSResult datasetResult =
                parseDataset(datasetPosition, itemEnd, sequenceDepth, false);
            if (datasetResult == DSResult::Fatal) {
                return false;
            }
            position = itemEnd;
        }

        if (declaredLength == kUndefinedLength && !sawSequenceDelimiter) {
            addFinding(FindingCode::UndefinedSequenceMissingDelimiter, Severity::Critical,
                       tagGroup(ownerTag), tagElement(ownerTag), ownerOffset,
                       "undefined-length sequence ends without a Sequence Delimitation Item "
                       "(FFFE,E0DD); possible truncation or nesting bomb");
            return false;
        }

        nextPosition = position;
        return true;
    }

    bool parseEncapsulatedPixelData(std::size_t valueStart, std::size_t windowEnd,
                                     std::uint32_t ownerTag, std::size_t ownerOffset,
                                     std::size_t& nextPosition) {
        std::size_t position = valueStart;
        bool botSeen = false;
        bool sawSequenceDelimiter = false;
        std::size_t botItemOffset = 0;
        std::size_t botValueOffset = 0;
        std::size_t botLength = 0;
        std::size_t botBase = 0;
        std::size_t sequenceDelimiterOffset = 0;
        std::vector<FragmentSpan> fragments;

        while (position < windowEnd) {
            if (windowEnd - position < 8 || !inRange(buffer_, position, 8)) {
                addFinding(FindingCode::UndefinedSequenceMissingDelimiter, Severity::Critical,
                           tagGroup(ownerTag), tagElement(ownerTag), ownerOffset,
                           "encapsulated Pixel Data is truncated before the Sequence "
                           "Delimitation Item");
                return false;
            }

            const std::uint32_t itemTag = loadTag(buffer_.data() + position, endian_);
            const std::uint32_t itemLength = loadU32(buffer_.data() + position + 4, endian_);

            if (itemTag == kSeqDelimTag) {
                if (itemLength != 0) {
                    addFinding(FindingCode::DelimiterMalformed, Severity::High, 0xFFFE, 0xE0DD,
                               position, "Pixel Data Sequence Delimitation Item has non-zero length");
                }
                sawSequenceDelimiter = true;
                sequenceDelimiterOffset = position;
                position += 8;
                break;
            }

            if (itemTag == kItemDelimTag || itemTag != kItemTag) {
                addFinding(FindingCode::SequenceStructureInvalid, Severity::High, 0xFFFE,
                           tagElement(itemTag), position,
                           "encapsulated Pixel Data stream contains an invalid item tag");
                return false;
            }

            ++result_.items;
            if (result_.items > options_.maxItems) {
                addFinding(FindingCode::ItemCountExceeded, Severity::Critical, 0xFFFE, 0xE000,
                           position,
                           "encapsulated Pixel Data Item count exceeds safety limit");
                return false;
            }

            const std::size_t itemOffset = position;
            const std::size_t itemValueOffset = position + 8;

            if (itemLength == kUndefinedLength) {
                addFinding(FindingCode::SequenceStructureInvalid, Severity::High, 0xFFFE,
                           0xE000, itemOffset,
                           "Fragment/BOT Item in encapsulated Pixel Data must use a defined "
                           "length");
                return false;
            }

            const std::uint64_t itemEnd64 =
                static_cast<std::uint64_t>(itemValueOffset) + itemLength;
            if (itemEnd64 > windowEnd || itemEnd64 > buffer_.size()) {
                addFinding(FindingCode::ItemLengthExceedsBuffer, Severity::Critical, 0xFFFE,
                           0xE000, itemOffset,
                           "encapsulated fragment Item length " +
                               std::to_string(itemLength) + " exceeds the buffer");
                return false;
            }
            if (itemLength & 1u) {
                addFinding(FindingCode::ItemOddLength, Severity::High, 0xFFFE, 0xE000,
                           itemOffset,
                           "encapsulated Item has odd length " + std::to_string(itemLength));
            }

            const std::size_t itemEnd = static_cast<std::size_t>(itemEnd64);
            if (!botSeen) {
                botSeen = true;
                botItemOffset = itemOffset;
                botValueOffset = itemValueOffset;
                botLength = static_cast<std::size_t>(itemLength);
                botBase = itemEnd;
            } else {
                fragments.push_back({itemOffset, itemValueOffset,
                                     static_cast<std::size_t>(itemLength)});
            }
            position = itemEnd;
        }

        if (!sawSequenceDelimiter) {
            addFinding(FindingCode::UndefinedSequenceMissingDelimiter, Severity::Critical,
                       tagGroup(ownerTag), tagElement(ownerTag), ownerOffset,
                       "encapsulated Pixel Data (7FE0,0010) is missing its Sequence "
                       "Delimitation Item; truncated stream");
            return false;
        }

        if (options_.checkBot) {
            analyzeBasicOffsetTable(botItemOffset, botValueOffset, botLength, botBase,
                                    fragments, sequenceDelimiterOffset);
        }

        nextPosition = position;
        return true;
    }

    void analyzeBasicOffsetTable(std::size_t botItemOffset, std::size_t botValueOffset,
                                 std::size_t botLength, std::size_t baseOffset,
                                 const std::vector<FragmentSpan>& fragments,
                                 std::size_t encapsulatedEnd) {
        if (botLength % 4 != 0) {
            addFinding(FindingCode::BotLengthNotMultipleOf4, Severity::High, 0x7FE0, 0x0010,
                       botItemOffset,
                       "Basic Offset Table Item length " + std::to_string(botLength) +
                           " is not a multiple of the 4-byte offset width");
        }

        const std::size_t offsetCount = botLength / 4;
        std::vector<std::uint32_t> offsets;
        offsets.reserve(offsetCount);
        for (std::size_t i = 0; i < offsetCount; ++i) {
            const std::size_t offsetPosition = botValueOffset + i * 4;
            if (!inRange(buffer_, offsetPosition, 4)) {
                addFinding(FindingCode::TruncatedData, Severity::Critical, 0x7FE0, 0x0010,
                           offsetPosition, "truncated BOT offset entry");
                return;
            }
            const std::uint32_t offset = loadU32(buffer_.data() + offsetPosition, Endian::Little);
            offsets.push_back(offset);
            result_.botOffsets.push_back(offset);
        }

        bool havePreviousTarget = false;
        std::uint64_t previousTarget = 0;

        for (std::size_t i = 0; i < offsets.size(); ++i) {
            const std::uint32_t offset = offsets[i];
            const std::size_t entryOffset = botValueOffset + i * 4;
            const std::uint64_t target64 =
                static_cast<std::uint64_t>(baseOffset) + static_cast<std::uint64_t>(offset);
            const std::uint32_t wrapped = static_cast<std::uint32_t>(target64 & 0xFFFFFFFFULL);

            if (target64 > 0xFFFFFFFFULL &&
                static_cast<std::uint64_t>(wrapped) < buffer_.size()) {
                addFinding(FindingCode::BotOffsetWrapAround, Severity::Critical, 0x7FE0, 0x0010,
                           entryOffset,
                           "BOT offset[" + std::to_string(i) + "]=" + hexU32(offset) +
                               " plus base " + std::to_string(baseOffset) +
                               " wraps a 32-bit pointer to " + std::to_string(wrapped) +
                               " inside the buffer");
            }

            if (target64 > encapsulatedEnd || target64 > buffer_.size()) {
                addFinding(FindingCode::BotOffsetOutOfBounds, Severity::Critical, 0x7FE0,
                           0x0010, entryOffset,
                           "BOT offset[" + std::to_string(i) + "]=" + hexU32(offset) +
                               " targets file offset " + std::to_string(target64) +
                               " beyond encapsulated stream end " +
                               std::to_string(encapsulatedEnd));
                continue;
            }

            const std::size_t target = static_cast<std::size_t>(target64);

            if (havePreviousTarget && target64 <= previousTarget) {
                addFinding(FindingCode::BotOffsetOverlap, Severity::High, 0x7FE0, 0x0010,
                           entryOffset,
                           "BOT offsets are not strictly increasing at index " +
                               std::to_string(i) + "; frame ranges overlap");
            }
            previousTarget = target64;
            havePreviousTarget = true;

            bool pointsAtFragmentTag = false;
            bool pointsInsideFragment = false;
            for (const FragmentSpan& fragment : fragments) {
                if (fragment.tagOffset == target) {
                    pointsAtFragmentTag = true;
                    break;
                }
                const std::size_t fragmentEnd = fragment.valueOffset + fragment.length;
                if (target >= fragment.tagOffset && target < fragmentEnd) {
                    pointsInsideFragment = true;
                }
            }

            if (!pointsAtFragmentTag) {
                if (pointsInsideFragment) {
                    addFinding(FindingCode::BotOffsetOverlap, Severity::High, 0x7FE0, 0x0010,
                               entryOffset,
                               "BOT offset[" + std::to_string(i) +
                                   "] points inside a Fragment Item instead of at its "
                                   "Item Tag; offset overlaps fragment framing");
                } else {
                    addFinding(FindingCode::BotTargetNotFragment, Severity::High, 0x7FE0,
                               0x0010, entryOffset,
                               "BOT offset[" + std::to_string(i) +
                                   "] does not point at any Fragment Item Tag");
                }
            }
        }
    }

    void handlePrivateElement(std::uint16_t group, std::uint16_t element,
                              const ElementHeader& header, std::size_t valueStart,
                              std::size_t elementOffset) {
        if (element >= 0x0010u && element <= 0x00FFu) {
            const std::string creator =
                decodePaddedString(buffer_, valueStart, header.length);
            if (header.length > kMaxPrivateCreatorLength ||
                creator.size() > kMaxPrivateCreatorLength) {
                addFinding(FindingCode::PrivateTagInflation, Severity::High, group, element,
                           elementOffset,
                           "Private Creator " + tagText(group, element) + " declares " +
                               std::to_string(header.length) +
                               " bytes (decoded " + std::to_string(creator.size()) +
                               "), exceeding the 64-byte LO limit; malformed private tag "
                               "inflation");
            }
            const std::uint8_t blockPrefix = static_cast<std::uint8_t>(element & 0x00FFu);
            privateCreators_[{group, blockPrefix}] = creator;
            return;
        }

        if (element >= 0x1000u) {
            const std::uint8_t blockPrefix = static_cast<std::uint8_t>(element >> 8);
            if (blockPrefix >= 0x10u &&
                privateCreators_.find({group, blockPrefix}) == privateCreators_.end()) {
                addFinding(FindingCode::PrivateTagUndeclaredBlock, Severity::High, group,
                           element, elementOffset,
                           "private data tag " + tagText(group, element) +
                               " uses block prefix " + hexU32(blockPrefix) +
                               " without a matching Private Creator " +
                               tagText(group, static_cast<std::uint16_t>(0x0000 | blockPrefix)));
            }
        }

        if (header.length > 64u * 1024u * 1024u) {
            addFinding(FindingCode::PrivateTagInflation, Severity::High, group, element,
                       elementOffset,
                       "private tag " + tagText(group, element) + " declares inflated length " +
                           std::to_string(header.length));
        }
    }
};

}  // namespace

const char* findingCodeName(FindingCode code) {
    switch (code) {
        case FindingCode::Ok: return "OK";
        case FindingCode::FileOpenFailed: return "FILE_OPEN_FAILED";
        case FindingCode::FileTooShort: return "FILE_TOO_SHORT";
        case FindingCode::BadPreambleMagic: return "BAD_PREAMBLE_MAGIC";
        case FindingCode::NonZeroPreamble: return "NON_ZERO_PREAMBLE";
        case FindingCode::DatasetMissing: return "DATASET_MISSING";
        case FindingCode::TruncatedData: return "TRUNCATED_DATA";
        case FindingCode::LengthExceedsBuffer: return "LENGTH_EXCEEDS_BUFFER";
        case FindingCode::OddValueLength: return "ODD_VALUE_LENGTH";
        case FindingCode::UnknownVr: return "UNKNOWN_VR";
        case FindingCode::VrReservedBitsNonZero: return "VR_RESERVED_BITS_NON_ZERO";
        case FindingCode::TagOrderViolation: return "TAG_ORDER_VIOLATION";
        case FindingCode::UndefinedLengthNotAllowed: return "UNDEFINED_LENGTH_NOT_ALLOWED";
        case FindingCode::MetaGroupLengthMismatch: return "META_GROUP_LENGTH_MISMATCH";
        case FindingCode::MissingTransferSyntaxUid: return "MISSING_TRANSFER_SYNTAX_UID";
        case FindingCode::UnknownTransferSyntaxUid: return "UNKNOWN_TRANSFER_SYNTAX_UID";
        case FindingCode::UnsupportedTransferSyntax: return "UNSUPPORTED_TRANSFER_SYNTAX";
        case FindingCode::ItemHeaderTruncated: return "ITEM_HEADER_TRUNCATED";
        case FindingCode::ItemLengthExceedsBuffer: return "ITEM_LENGTH_EXCEEDS_BUFFER";
        case FindingCode::ItemOddLength: return "ITEM_ODD_LENGTH";
        case FindingCode::SequenceStructureInvalid: return "SEQUENCE_STRUCTURE_INVALID";
        case FindingCode::DelimiterMalformed: return "DELIMITER_MALFORMED";
        case FindingCode::SequenceTruncated: return "SEQUENCE_TRUNCATED";
        case FindingCode::UndefinedSequenceMissingDelimiter:
            return "UNDEFINED_SEQUENCE_MISSING_DELIMITER";
        case FindingCode::UndefinedItemMissingDelimiter:
            return "UNDEFINED_ITEM_MISSING_DELIMITER";
        case FindingCode::NestingDepthExceeded: return "NESTING_DEPTH_EXCEEDED";
        case FindingCode::ItemCountExceeded: return "ITEM_COUNT_EXCEEDED";
        case FindingCode::BotLengthNotMultipleOf4: return "BOT_LENGTH_NOT_MULTIPLE_OF_4";
        case FindingCode::BotOffsetWrapAround: return "BOT_OFFSET_WRAP_AROUND";
        case FindingCode::BotOffsetOutOfBounds: return "BOT_OFFSET_OUT_OF_BOUNDS";
        case FindingCode::BotOffsetOverlap: return "BOT_OFFSET_OVERLAP";
        case FindingCode::BotTargetNotFragment: return "BOT_TARGET_NOT_FRAGMENT";
        case FindingCode::PrivateCreatorMalformed: return "PRIVATE_CREATOR_MALFORMED";
        case FindingCode::PrivateTagUndeclaredBlock: return "PRIVATE_TAG_UNDECLARED_BLOCK";
        case FindingCode::PrivateTagInflation: return "PRIVATE_TAG_INFLATION";
    }
    return "UNKNOWN_FINDING";
}

const char* severityName(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Low: return "LOW";
        case Severity::Medium: return "MEDIUM";
        case Severity::High: return "HIGH";
        case Severity::Critical: return "CRITICAL";
    }
    return "?";
}

Severity defaultSeverity(FindingCode code) {
    switch (code) {
        case FindingCode::Ok:
        case FindingCode::NonZeroPreamble:
            return Severity::Info;
        case FindingCode::DatasetMissing:
            return Severity::Low;
        case FindingCode::UnknownTransferSyntaxUid:
        case FindingCode::UndefinedLengthNotAllowed:
            return Severity::Medium;
        case FindingCode::UnknownVr:
        case FindingCode::OddValueLength:
        case FindingCode::VrReservedBitsNonZero:
        case FindingCode::TagOrderViolation:
        case FindingCode::MetaGroupLengthMismatch:
        case FindingCode::MissingTransferSyntaxUid:
        case FindingCode::UnsupportedTransferSyntax:
        case FindingCode::ItemOddLength:
        case FindingCode::DelimiterMalformed:
        case FindingCode::SequenceStructureInvalid:
        case FindingCode::BotLengthNotMultipleOf4:
        case FindingCode::BotOffsetOverlap:
        case FindingCode::BotTargetNotFragment:
        case FindingCode::PrivateCreatorMalformed:
        case FindingCode::PrivateTagUndeclaredBlock:
        case FindingCode::PrivateTagInflation:
            return Severity::High;
        case FindingCode::FileOpenFailed:
        case FindingCode::FileTooShort:
        case FindingCode::BadPreambleMagic:
        case FindingCode::TruncatedData:
        case FindingCode::LengthExceedsBuffer:
        case FindingCode::ItemHeaderTruncated:
        case FindingCode::ItemLengthExceedsBuffer:
        case FindingCode::SequenceTruncated:
        case FindingCode::UndefinedSequenceMissingDelimiter:
        case FindingCode::UndefinedItemMissingDelimiter:
        case FindingCode::NestingDepthExceeded:
        case FindingCode::ItemCountExceeded:
        case FindingCode::BotOffsetWrapAround:
        case FindingCode::BotOffsetOutOfBounds:
            return Severity::Critical;
    }
    return Severity::High;
}

std::string formatFinding(const Finding& finding) {
    std::ostringstream out;
    out << "[" << severityName(finding.severity) << "] " << findingCodeName(finding.code) << " "
        << tagText(finding.group, finding.element) << " @offset " << finding.offset;
    if (!finding.message.empty()) {
        out << " - " << finding.message;
    }
    return out.str();
}

bool ScanResult::hasCode(FindingCode code) const {
    return std::any_of(findings.begin(), findings.end(),
                       [code](const Finding& finding) { return finding.code == code; });
}

std::size_t ScanResult::countCode(FindingCode code) const {
    return static_cast<std::size_t>(
        std::count_if(findings.begin(), findings.end(),
                      [code](const Finding& finding) { return finding.code == code; }));
}

bool ScanResult::clean() const {
    return findings.empty();
}

std::string ScanResult::report() const {
    std::ostringstream out;
    out << "DICOM Guard scan result: " << (blocked ? "BLOCKED" : "ACCEPTED") << "\n";
    out << "Transfer Syntax: "
        << (transferSyntax.uid.empty() ? std::string("<none>") : transferSyntax.uid) << " ("
        << transferSyntax.name << ")\n";
    if (!sopClassUid.empty()) {
        out << "SOP Class UID: " << sopClassUid << "\n";
    }
    if (!sopInstanceUid.empty()) {
        out << "SOP Instance UID: " << sopInstanceUid << "\n";
    }
    out << "Data elements parsed: " << dataElements << ", items: " << items
        << ", max nesting depth: " << maxDepthSeen << "\n";
    out << "Findings: " << findings.size();
    if (suppressedFindings != 0) {
        out << " (" << suppressedFindings << " additional findings suppressed by cap)";
    }
    out << "\n";
    for (const Finding& finding : findings) {
        out << "  " << formatFinding(finding) << "\n";
    }
    return out.str();
}

ScanResult scanBytes(const std::uint8_t* data, std::size_t size, const Options& options) {
    if (data == nullptr || size == 0) {
        ScanResult result;
        result.completed = false;
        result.blocked = true;
        Finding finding;
        finding.code = FindingCode::FileTooShort;
        finding.severity = Severity::Critical;
        finding.message = "null or empty input buffer";
        result.findings.push_back(std::move(finding));
        return result;
    }
    const std::vector<Byte> buffer(data, data + size);
    Scanner scanner(buffer, options);
    return scanner.run();
}

ScanResult scan(const std::vector<std::uint8_t>& data, const Options& options) {
    return scanBytes(data.empty() ? nullptr : data.data(), data.size(), options);
}

ScanResult scanFile(const std::string& path, const Options& options) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        ScanResult result;
        result.completed = false;
        result.blocked = true;
        Finding finding;
        finding.code = FindingCode::FileOpenFailed;
        finding.severity = Severity::Critical;
        finding.message = "cannot open file: " + path;
        result.findings.push_back(std::move(finding));
        return result;
    }
    const std::streamoff length = stream.tellg();
    if (length < 0) {
        ScanResult result;
        result.completed = false;
        result.blocked = true;
        Finding finding;
        finding.code = FindingCode::FileOpenFailed;
        finding.severity = Severity::Critical;
        finding.message = "cannot determine file size: " + path;
        result.findings.push_back(std::move(finding));
        return result;
    }
    std::vector<Byte> buffer(static_cast<std::size_t>(length));
    stream.seekg(0, std::ios::beg);
    if (length > 0 &&
        !stream.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(length))) {
        ScanResult result;
        result.completed = false;
        result.blocked = true;
        Finding finding;
        finding.code = FindingCode::FileOpenFailed;
        finding.severity = Severity::Critical;
        finding.message = "failed reading file: " + path;
        result.findings.push_back(std::move(finding));
        return result;
    }
    return scan(buffer, options);
}

}  // namespace dicom_guard
