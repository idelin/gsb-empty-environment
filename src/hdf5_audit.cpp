// hdf5_audit.cpp - pure C++17 implementation of the HDF5 static auditor.

#include "hdf5_audit/hdf5_audit.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <new>
#include <fstream>
#include <sstream>
#include <unordered_set>
#include <unordered_map>
#include <utility>

namespace hdf5audit {

namespace {

[[maybe_unused]] constexpr uint16_t MSG_NULL = 0x0000;
[[maybe_unused]] constexpr uint16_t MSG_DATASPACE = 0x0001;
[[maybe_unused]] constexpr uint16_t MSG_LINK_INFO = 0x0002;
[[maybe_unused]] constexpr uint16_t MSG_DATATYPE = 0x0003;
[[maybe_unused]] constexpr uint16_t MSG_FILL_VALUE_OLD = 0x0004;
[[maybe_unused]] constexpr uint16_t MSG_FILL_VALUE = 0x0005;
[[maybe_unused]] constexpr uint16_t MSG_LINK = 0x0006;
[[maybe_unused]] constexpr uint16_t MSG_EXTERNAL_FILE = 0x0007;
[[maybe_unused]] constexpr uint16_t MSG_DATA_LAYOUT = 0x0008;
[[maybe_unused]] constexpr uint16_t MSG_GROUP_INFO = 0x000A;
[[maybe_unused]] constexpr uint16_t MSG_FILTER_PIPELINE = 0x000B;
[[maybe_unused]] constexpr uint16_t MSG_ATTRIBUTE = 0x000C;
[[maybe_unused]] constexpr uint16_t MSG_OBJECT_CONT = 0x0010;
[[maybe_unused]] constexpr uint16_t MSG_SYMBOL_TABLE = 0x0011;
[[maybe_unused]] constexpr uint16_t MSG_ATTRIBUTE_INFO = 0x0017;

constexpr uint32_t FILTER_DEFLATE = 1;
constexpr uint32_t FILTER_SZIP = 4;
constexpr uint32_t FILTER_NBIT = 5;
constexpr uint32_t FILTER_SCALEOFFSET = 6;

enum class SbErr { Ok, BadVersion, BadSize, Truncated };
enum class MsgMode { Classic8, Compact4, Compact6 };
enum class TreeKind { Group, Chunk };

struct View {
    const uint8_t* data = nullptr;
    uint64_t size = 0;

    bool ok(uint64_t offset, uint64_t length) const {
        return offset <= size && length <= size - offset;
    }
    uint8_t u8(uint64_t offset) const { return data[offset]; }
    uint16_t u16(uint64_t offset) const {
        return static_cast<uint16_t>(data[offset]) |
               static_cast<uint16_t>(static_cast<uint16_t>(data[offset + 1]) << 8);
    }
    uint32_t u32(uint64_t offset) const {
        return static_cast<uint32_t>(data[offset]) |
               (static_cast<uint32_t>(data[offset + 1]) << 8) |
               (static_cast<uint32_t>(data[offset + 2]) << 16) |
               (static_cast<uint32_t>(data[offset + 3]) << 24);
    }
    uint64_t u64(uint64_t offset) const {
        uint64_t value = 0;
        for (unsigned i = 0; i < 8; ++i) {
            value |= static_cast<uint64_t>(data[offset + i]) << (8 * i);
        }
        return value;
    }
    uint64_t readWidth(uint64_t offset, unsigned width) const {
        uint64_t value = 0;
        for (unsigned i = 0; i < width; ++i) {
            value |= static_cast<uint64_t>(data[offset + i]) << (8 * i);
        }
        return value;
    }
};

bool widthValid(unsigned width) { return width == 1 || width == 2 || width == 4 || width == 8; }

uint64_t undefMask(unsigned width) {
    return width == 8 ? UINT64_MAX : ((1ULL << (8 * width)) - 1);
}

bool isUndef(uint64_t value, unsigned width) { return value == undefMask(width); }

bool checkedMul(uint64_t a, uint64_t b, uint64_t& result) {
    result = a * b;
    return a != 0 && result / a != b;
}

std::string hex64(uint64_t value) {
    static const char digits[] = "0123456789abcdef";
    std::string out = "0x";
    bool started = false;
    for (int i = 60; i >= 0; i -= 4) {
        unsigned nibble = static_cast<unsigned>((value >> i) & 0xFu);
        if (nibble != 0 || started || i == 0) {
            out.push_back(digits[nibble]);
            started = true;
        }
    }
    return out;
}

std::string decimal(uint64_t value) { return std::to_string(value); }

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x",
                                 static_cast<unsigned char>(c));
                    out += buf;
                } else {
                    out.push_back(c);
                }
        }
    }
    return out;
}

struct RawMessage {
    uint16_t type = 0;
    uint8_t flags = 0;
    uint64_t headerOffset = 0;
    uint64_t dataOffset = 0;
    uint32_t dataLength = 0;
};

struct ExtractResult {
    bool cleanEnd = false;
    bool truncatedHeader = false;
    bool truncatedData = false;
    bool budgetHit = false;
};

struct FilterInfo {
    uint16_t id = 0;
    uint16_t flags = 0;
    std::vector<uint32_t> values;
};

// Accumulated interpretation of one object header (including continuation
// blocks that belong to the same header).
struct OhAnalysis {
    bool hasDataspace = false;
    uint8_t dataspaceVersion = 0;
    uint32_t rank = 0;
    std::vector<uint64_t> dims;
    bool productOverflow = false;
    uint64_t product = 1;

    bool hasDatatype = false;
    uint32_t typeSize = 0;

    bool hasLayout = false;
    uint8_t layoutVersion = 0;
    uint8_t layoutClass = 0;  // 0 contiguous, 1 chunked, 2 compact, 3 virtual
    uint8_t chunkRank = 0;
    uint8_t chunkIndexType = 0;  // 1 = v1 B-tree, 2 = v2 B-tree
    std::vector<uint64_t> chunkDims;
    uint64_t chunkIndexAddress = 0;

    bool hasFilterPipeline = false;
    std::vector<FilterInfo> filters;
};

struct HeapRegion {
    uint64_t start = 0;
    uint64_t size = 0;
};

struct TreeWalkOptions {
    TreeKind kind = TreeKind::Group;
    uint32_t rank = 0;
    uint32_t typeSize = 1;
    uint64_t logicalChunkBytes = 0;
    bool hasCompressionFilter = false;
    const HeapRegion* heap = nullptr;
    std::string context;
};

class Auditor {
public:
    Auditor(const uint8_t* data, size_t size, Config config)
        : view_{data, static_cast<uint64_t>(size)}, config_(std::move(config)) {}

    AuditReport run() {
        report_.fileSize = view_.size;
        if (view_.size == 0) {
            add(Code::EmptyInput, Severity::Critical, "input buffer is empty");
            return finish();
        }
        locateSuperblock();
        if (!report_.superblock.located) {
            return finish();
        }
        if (report_.superblock.eofAddress != undefMask(offsetSize_) &&
            report_.superblock.eofAddress > view_.size) {
            unsigned eofFieldRelative =
                (report_.superblock.version == 0) ? (24u + 2u * offsetSize_)
                                                  : (12u + 2u * offsetSize_);
            add(Code::SuperblockAddressOutOfBounds, Severity::Error,
                "superblock EOF address " + hex64(report_.superblock.eofAddress) +
                    " exceeds file size " + decimal(view_.size),
                report_.superblock.magicOffset + eofFieldRelative);
        }
        enqueueOh(report_.superblock.rootOhAddress, "superblock.root-group");
        drainOhQueue();
        return finish();
    }

private:
    View view_;
    Config config_;
    AuditReport report_;
    unsigned offsetSize_ = 8;
    unsigned lengthSize_ = 8;

    struct OhRef {
        uint64_t address;
        std::string context;
    };
    std::vector<OhRef> ohQueue_;
    std::unordered_set<uint64_t> ohSeen_;
    std::unordered_set<uint64_t> contGlobalSeen_;

    AuditReport finish() {
        report_.accepted = true;
        for (const Finding& f : report_.findings) {
            if (f.severity >= Severity::Error) {
                report_.accepted = false;
                break;
            }
        }
        return report_;
    }

    void add(Code code, Severity severity, std::string message,
             uint64_t offset = 0, std::string context = {}) {
        if (report_.findings.size() >= config_.maxFindings) {
            report_.truncatedFindings = true;
            return;
        }
        report_.findings.push_back(
            Finding{code, severity, std::move(message), offset, std::move(context)});
    }

    static unsigned messageHeaderSize(MsgMode mode) {
        switch (mode) {
            case MsgMode::Classic8: return 8;
            case MsgMode::Compact4: return 4;
            case MsgMode::Compact6: return 6;
        }
        return 8;
    }

    // ---- superblock -----------------------------------------------------

    SbErr decodeSuperblock(uint64_t offset, SuperblockInfo& info) {
        if (!view_.ok(offset, 16)) {
            return SbErr::Truncated;
        }
        uint8_t version = view_.u8(offset + 8);
        info.magicOffset = offset;
        info.version = version;

        unsigned osOff = (version == 0) ? 13u : 9u;
        unsigned lsOff = (version == 0) ? 14u : 10u;
        uint8_t os = view_.u8(offset + osOff);
        uint8_t ls = view_.u8(offset + lsOff);
        info.offsetSize = os;
        info.lengthSize = ls;

        if (version != 0 && version != 2 && version != 3) {
            return SbErr::BadVersion;
        }
        if (!widthValid(os) || !widthValid(ls)) {
            return SbErr::BadSize;
        }
        offsetSize_ = os;
        lengthSize_ = ls;

        if (version == 0) {
            if (!view_.ok(offset, 24)) {
                return SbErr::Truncated;
            }
            info.groupLeafK = view_.u16(offset + 16);
            info.groupInternalK = view_.u16(offset + 18);
            info.consistencyFlags = view_.u32(offset + 20);

            uint64_t addresses = offset + 24;
            if (!view_.ok(addresses, static_cast<uint64_t>(4) * os)) {
                return SbErr::Truncated;
            }
            info.baseAddress = view_.readWidth(addresses, os);
            info.freeSpaceAddress = view_.readWidth(addresses + os, os);
            info.eofAddress = view_.readWidth(addresses + 2 * os, os);
            info.driverBlockAddress = view_.readWidth(addresses + 3 * os, os);

            uint64_t rootEntry = addresses + 4ULL * os;
            if (!view_.ok(rootEntry, static_cast<uint64_t>(ls) + os + 24)) {
                return SbErr::Truncated;
            }
            info.rootLinkNameOffset = view_.readWidth(rootEntry, ls);
            info.rootOhAddress = view_.readWidth(rootEntry + ls, os);
            info.rootCacheType = view_.u32(rootEntry + ls + os);
            uint64_t scratch = rootEntry + ls + os + 8;
            info.rootScratchBTree = view_.readWidth(scratch, os);
            info.rootScratchHeap = view_.readWidth(scratch + os, os);
            info.totalHeaderSize = static_cast<uint32_t>(
                rootEntry + ls + os + 24 - offset);
        } else {
            uint64_t fields = offset + 12;
            if (!view_.ok(fields, static_cast<uint64_t>(4) * os + 4)) {
                return SbErr::Truncated;
            }
            info.baseAddress = view_.readWidth(fields, os);
            info.extensionAddress = view_.readWidth(fields + os, os);
            info.eofAddress = view_.readWidth(fields + 2 * os, os);
            info.rootOhAddress = view_.readWidth(fields + 3 * os, os);
            info.checksum = view_.u32(fields + 4ULL * os);
            info.totalHeaderSize = static_cast<uint32_t>(16 + 4ULL * os);
        }
        info.located = true;
        return SbErr::Ok;
    }

    void reportSuperblockDecodeError(uint64_t offset, SbErr error) {
        uint8_t version = view_.ok(offset + 8, 1) ? view_.u8(offset + 8) : 0;
        if (error == SbErr::BadVersion) {
            add(Code::UnsupportedSuperblockVersion, Severity::Critical,
                "unsupported superblock version " + decimal(version) +
                    " (expected 0, 2 or 3)",
                offset + 8);
            return;
        }
        if (error == SbErr::BadSize) {
            unsigned osOff = (version == 0) ? 13u : 9u;
            unsigned lsOff = (version == 0) ? 14u : 10u;
            uint8_t os = view_.u8(offset + osOff);
            uint8_t ls = view_.u8(offset + lsOff);
            if (!widthValid(os)) {
                add(Code::InvalidOffsetSize, Severity::Critical,
                    "illegal offsetSize " + decimal(os) +
                        " (allowed: 1, 2, 4, 8)",
                    offset + osOff);
            }
            if (!widthValid(ls)) {
                add(Code::InvalidLengthSize, Severity::Critical,
                    "illegal lengthSize " + decimal(ls) +
                        " (allowed: 1, 2, 4, 8)",
                    offset + lsOff);
            }
            return;
        }
        add(Code::SuperblockTruncated, Severity::Critical,
            "superblock at " + hex64(offset) + " is truncated", offset);
    }

    void locateSuperblock() {
        uint32_t candidates = 0;
        for (uint64_t i = 0; i + 8 <= view_.size; ++i) {
            if (std::memcmp(view_.data + i, kHdf5Signature, 8) != 0) {
                continue;
            }
            ++candidates;
            SuperblockInfo info;
            SbErr error = decodeSuperblock(i, info);
            if (error == SbErr::Ok) {
                report_.superblock = info;
                if (i != 0) {
                    add(Code::UserBlockDetected, Severity::Info,
                        "HDF5 superblock signature located at non-zero offset " +
                            hex64(i) + " (user block prefix)",
                        i);
                }
                return;
            }
            if (candidates <= 8) {
                reportSuperblockDecodeError(i, error);
            }
            if (candidates >= config_.maxMagicCandidates) {
                break;
            }
        }
        if (!report_.superblock.located && candidates == 0) {
            add(Code::MagicNotFound, Severity::Critical,
                "HDF5 superblock signature (\\x89HDF\\r\\n\\x1a\\n) not found");
        }
    }

    // ---- object header work queue --------------------------------------

    void enqueueOh(uint64_t address, std::string context) {
        if (isUndef(address, offsetSize_)) {
            add(Code::RootObjectHeaderMissing, Severity::Error,
                "object header address is undefined", 0, context);
            return;
        }
        ohQueue_.push_back(OhRef{address, std::move(context)});
    }

    void drainOhQueue() {
        while (!ohQueue_.empty()) {
            OhRef ref = std::move(ohQueue_.back());
            ohQueue_.pop_back();
            if (ohSeen_.count(ref.address) != 0) {
                continue;
            }
            if (ohSeen_.size() >= config_.maxObjectHeaders) {
                add(Code::HierarchyBudgetExceeded, Severity::Error,
                    "object header visit budget (" +
                        decimal(config_.maxObjectHeaders) + ") exceeded",
                    ref.address, ref.context);
                return;
            }
            ohSeen_.insert(ref.address);
            ++report_.stats.objectHeadersVisited;
            parseObjectHeader(ref.address, ref.context);
        }
    }

    void parseObjectHeader(uint64_t address, const std::string& context) {
        if (!view_.ok(address, 1)) {
            add(Code::ObjectHeaderTruncated, Severity::Error,
                "object header address outside file", address, context);
            return;
        }
        uint8_t version = view_.u8(address);
        OhAnalysis analysis;
        if (version == 1) {
            parseOhV1(address, context, analysis);
        } else if (version == 2) {
            parseOhV2(address, context, analysis);
        } else {
            add(Code::ObjectHeaderVersionUnsupported, Severity::Error,
                "unsupported object header version " + decimal(version) +
                    " (expected 1 or 2)",
                address, context);
            return;
        }
        if (analysis.hasDataspace && analysis.hasLayout &&
            analysis.layoutClass == 1) {
            analyzeChunkedDataset(analysis, context);
        }
    }

    std::vector<RawMessage> extractMessages(uint64_t start, uint64_t length,
                                           MsgMode mode, ExtractResult& result) {
        std::vector<RawMessage> messages;
        if (!view_.ok(start, length)) {
            result.truncatedData = true;
            length = view_.size > start ? view_.size - start : 0;
        }
        const uint64_t end = start + length;
        uint64_t p = start;
        const unsigned headerSize = messageHeaderSize(mode);
        while (p < end) {
            if (messages.size() >= config_.maxMessagesPerStream) {
                result.budgetHit = true;
                add(Code::MessageChainBudgetExceeded, Severity::Error,
                    "message count per header/block budget (" +
                        decimal(config_.maxMessagesPerStream) + ") exceeded",
                    p);
                break;
            }
            if (end - p < headerSize) {
                result.truncatedHeader = true;
                break;
            }
            RawMessage message;
            message.headerOffset = p;
            message.flags = view_.u8(p + (mode == MsgMode::Classic8 ? 4 : 3));
            if (mode == MsgMode::Classic8) {
                message.type = view_.u16(p);
                message.dataLength = view_.u16(p + 2);
            } else if (mode == MsgMode::Compact4) {
                message.type = view_.u8(p);
                message.dataLength = view_.u16(p + 1);
            } else {
                message.type = view_.u8(p);
                message.dataLength = static_cast<uint32_t>(view_.u32(p + 1));
            }
            message.dataOffset = p + headerSize;
            uint64_t dataLength = message.dataLength;
            if (dataLength > end - message.dataOffset) {
                result.truncatedData = true;
                break;
            }
            messages.push_back(message);
            p = message.dataOffset + dataLength;
        }
        result.cleanEnd = (p == end) && !result.truncatedHeader &&
                          !result.truncatedData && !result.budgetHit;
        return messages;
    }

    void reportStreamTruncation(const ExtractResult& result,
                                uint64_t blockOffset,
                                const std::string& context) {
        if (result.truncatedHeader) {
            add(Code::MessageHeaderTruncated, Severity::Error,
                "message header truncated at end of object header block",
                blockOffset, context);
        }
        if (result.truncatedData) {
            add(Code::MessageDataTruncated, Severity::Error,
                "message data declares size beyond the object header block",
                blockOffset, context);
        }
    }

    // Dispatch a parsed message stream. Continuation messages are followed
    // inline while sharing the active ancestor path, which makes cycle
    // detection reliable instead of being masked by global de-duplication.
    void dispatchStream(const std::vector<RawMessage>& messages,
                        const std::string& context, OhAnalysis& analysis,
                        const ExtractResult& result, uint64_t blockOffset,
                        bool reportTruncation,
                        std::vector<uint64_t>& contPath, uint32_t contDepth) {
        if (reportTruncation) {
            reportStreamTruncation(result, blockOffset, context);
        }
        for (const RawMessage& message : messages) {
            ++report_.stats.messagesParsed;
            if (message.type == MSG_OBJECT_CONT) {
                followContinuationMessage(message, context, analysis,
                                          contPath, contDepth);
            } else {
                handleOrdinaryMessage(message, context, analysis);
            }
        }
    }

    void parseOhV1(uint64_t address, const std::string& context,
                   OhAnalysis& analysis) {
        if (!view_.ok(address, 12)) {
            add(Code::ObjectHeaderTruncated, Severity::Error,
                "v1 object header prefix requires 12 bytes", address, context);
            return;
        }
        uint16_t declaredCount = view_.u16(address + 2);
        uint32_t declaredSize = view_.u32(address + 4);
        uint64_t blockStart = address + 12;
        ExtractResult result;
        std::vector<RawMessage> messages =
            extractMessages(blockStart, declaredSize, MsgMode::Classic8, result);
        (void)declaredCount;
        std::vector<uint64_t> contPath;
        dispatchStream(messages, context, analysis, result, blockStart, true,
                       contPath, 0);
    }

    void parseOhV2(uint64_t address, const std::string& context,
                   OhAnalysis& analysis) {
        if (!view_.ok(address, 2)) {
            add(Code::ObjectHeaderTruncated, Severity::Error,
                "v2 object header prefix requires 2 bytes", address, context);
            return;
        }
        uint8_t flags = view_.u8(address + 1);
        if ((flags & 0xC0u) != 0 || (flags & 0x08u) != 0) {
            // Bits 6-7 are undefined; bit 3 is reserved in the base v2 format.
            add(Code::ObjectHeaderFlagsInvalid, Severity::Warning,
                "v2 object header flags 0x" +
                    [&] { char b[4]; std::snprintf(b, sizeof(b), "%02x", flags); return std::string(b); }() +
                    " contain reserved/unknown bits",
                address + 1, context);
        }
        uint64_t p = address + 2;
        if ((flags & 0x01u) != 0) {  // attribute creation order tracked: u16
            if (!view_.ok(p, 2)) {
                add(Code::ObjectHeaderTruncated, Severity::Error,
                    "v2 object header truncated in creation-order field", p, context);
                return;
            }
            p += 2;
        }
        if ((flags & 0x04u) != 0) {  // stored timestamps: four u32 values
            if (!view_.ok(p, 16)) {
                add(Code::ObjectHeaderTruncated, Severity::Error,
                    "v2 object header truncated in timestamp fields", p, context);
                return;
            }
            p += 16;
        }
        unsigned widthCode = (flags >> 4) & 0x3u;
        unsigned chunk0Width = widthCode == 0 ? 1 : widthCode == 1 ? 2
                                             : widthCode == 2 ? 4 : 8;
        if (!view_.ok(p, chunk0Width)) {
            add(Code::ObjectHeaderTruncated, Severity::Error,
                "v2 object header chunk0 size field truncated", p, context);
            return;
        }
        uint64_t chunk0Size = view_.readWidth(p, chunk0Width);
        p += chunk0Width;

        // The chunk0 size may denote either the message area length or the
        // total chunk length including this prefix. Try the compact v2 header
        // encoding first, then fall back to the classic 8-byte header.
        struct Candidate {
            MsgMode mode;
            uint64_t length;
        };
        std::vector<Candidate> candidates;
        uint64_t messageLen = chunk0Size;
        candidates.push_back({MsgMode::Compact4, messageLen});
        candidates.push_back({MsgMode::Compact6, messageLen});
        candidates.push_back({MsgMode::Classic8, messageLen});
        if (chunk0Size > p - address) {
            uint64_t chunkBodyLen = chunk0Size - (p - address);
            candidates.push_back({MsgMode::Compact4, chunkBodyLen});
            candidates.push_back({MsgMode::Classic8, chunkBodyLen});
        }

        bool dispatched = false;
        std::vector<uint64_t> contPath;
        for (const Candidate& candidate : candidates) {
            ExtractResult result;
            std::vector<RawMessage> messages =
                extractMessages(p, candidate.length, candidate.mode, result);
            if (result.cleanEnd && !messages.empty()) {
                dispatchStream(messages, context, analysis, result, p, false,
                               contPath, 0);
                dispatched = true;
                break;
            }
            if (result.cleanEnd && messages.empty() && candidate.length == 0) {
                dispatched = true;
                break;
            }
        }
        if (!dispatched) {
            ExtractResult result;
            std::vector<RawMessage> messages =
                extractMessages(p, chunk0Size, MsgMode::Compact4, result);
            dispatchStream(messages, context, analysis, result, p, true,
                           contPath, 0);
        }
    }

    // ---- message dispatch ----------------------------------------------

    void handleOrdinaryMessage(const RawMessage& message,
                               const std::string& context,
                               OhAnalysis& analysis) {
        uint64_t data = message.dataOffset;
        uint32_t length = message.dataLength;
        switch (message.type) {
            case MSG_NULL:
                break;
            case MSG_SYMBOL_TABLE:
                handleSymbolTableMessage(data, length, context);
                break;
            case MSG_LINK_INFO:
                handleLinkInfoMessage(data, length, context);
                break;
            case MSG_DATASPACE:
                parseDataspaceMessage(data, length, analysis, context);
                break;
            case MSG_DATATYPE:
                parseDatatypeMessage(data, length, analysis, context);
                break;
            case MSG_DATA_LAYOUT:
                parseLayoutMessage(data, length, analysis, context);
                break;
            case MSG_FILTER_PIPELINE:
                parseFilterPipelineMessage(data, length, analysis, context);
                break;
            default:
                break;
        }
    }

    void followContinuationMessage(const RawMessage& message,
                                   const std::string& context,
                                   OhAnalysis& analysis,
                                   std::vector<uint64_t>& path,
                                   uint32_t depth) {
        uint64_t data = message.dataOffset;
        uint32_t length = message.dataLength;
        unsigned need = offsetSize_ + lengthSize_;
        if (length < need || !view_.ok(data, need)) {
            add(Code::MessageDataTruncated, Severity::Error,
                "object header continuation message needs " +
                    decimal(need) + " bytes",
                data, context);
            return;
        }
        uint64_t continuationOffset = view_.readWidth(data, offsetSize_);
        uint64_t continuationLength = view_.readWidth(data + offsetSize_,
                                                       lengthSize_);
        std::string childContext = context + "/cont@" + hex64(continuationOffset);
        if (isUndef(continuationOffset, offsetSize_) ||
            continuationLength == 0 ||
            !view_.ok(continuationOffset, continuationLength)) {
            add(Code::ContinuationOffsetOutOfBounds, Severity::Critical,
                "continuation block [offset=" + hex64(continuationOffset) +
                    ", length=" + decimal(continuationLength) +
                    ") is outside the file or has an invalid length",
                data, childContext);
            return;
        }
        walkContinuationBlock(continuationOffset, continuationLength,
                              childContext, path, depth, analysis);
    }

    void walkContinuationBlock(uint64_t address, uint64_t length,
                               const std::string& context,
                               std::vector<uint64_t>& path, uint32_t depth,
                               OhAnalysis& analysis) {
        if (report_.stats.continuationBlocksVisited >=
            config_.maxContinuationBlocks) {
            add(Code::ContinuationBudgetExceeded, Severity::Error,
                "continuation block budget (" +
                    decimal(config_.maxContinuationBlocks) + ") exceeded",
                address, context);
            return;
        }
        if (depth >= config_.maxContinuationDepth) {
            add(Code::ContinuationDepthExceeded, Severity::Error,
                "continuation chain depth exceeds " +
                    decimal(config_.maxContinuationDepth),
                address, context);
            return;
        }
        if (std::find(path.begin(), path.end(), address) != path.end()) {
            add(Code::ContinuationCycle, Severity::Critical,
                "continuation block reference cycle detected at " +
                    hex64(address),
                address, context);
            return;
        }
        if (contGlobalSeen_.count(address) != 0) {
            return;
        }
        contGlobalSeen_.insert(address);
        path.push_back(address);
        ++report_.stats.continuationBlocksVisited;

        ExtractResult result;
        std::vector<RawMessage> messages =
            extractMessages(address, length, MsgMode::Classic8, result);
        dispatchStream(messages, context, analysis, result, address, true,
                       path, depth + 1);
        path.pop_back();
    }

    void handleSymbolTableMessage(uint64_t data, uint32_t length,
                                  const std::string& context) {
        unsigned need = 2 * offsetSize_;
        if (length < need || !view_.ok(data, need)) {
            add(Code::MessageDataTruncated, Severity::Error,
                "symbol table message needs two address fields", data, context);
            return;
        }
        uint64_t btreeAddress = view_.readWidth(data, offsetSize_);
        uint64_t heapAddress = view_.readWidth(data + offsetSize_, offsetSize_);
        validateGroupStab(btreeAddress, heapAddress, context + "/stab");
    }

    void handleLinkInfoMessage(uint64_t data, uint32_t length,
                               const std::string& context) {
        if (length < 2 || !view_.ok(data, 2)) {
            add(Code::MessageDataTruncated, Severity::Error,
                "link info message truncated", data, context);
            return;
        }
        uint8_t version = view_.u8(data);
        uint8_t flags = view_.u8(data + 1);
        uint64_t p = data + 2;
        if (version > 0) {
            add(Code::MessageDataTruncated, Severity::Warning,
                "unsupported link info message version " + decimal(version),
                data, context);
        }
        if ((flags & 0x01u) != 0) {
            if (!view_.ok(p, 2)) {
                add(Code::MessageDataTruncated, Severity::Error,
                    "link info creation-order field truncated", p, context);
                return;
            }
            p += 2;
        }
        if ((flags & 0x02u) != 0) {
            uint64_t needed = 2 * offsetSize_;
            if (static_cast<uint64_t>(length) < (p - data) + needed ||
                !view_.ok(p, needed)) {
                add(Code::MessageDataTruncated, Severity::Error,
                    "link info index addresses truncated", p, context);
                return;
            }
            uint64_t fractalHeap = view_.readWidth(p, offsetSize_);
            uint64_t v2BTree = view_.readWidth(p + offsetSize_, offsetSize_);
            (void)fractalHeap;
            validateV2BTree(v2BTree, context + "/link-info-v2btree");
        }
    }

    // ---- dataset metadata ----------------------------------------------

    void parseDataspaceMessage(uint64_t data, uint32_t length,
                               OhAnalysis& analysis, const std::string& context) {
        if (length < 4 || !view_.ok(data, 4)) {
            add(Code::DataspaceTruncated, Severity::Error,
                "dataspace message needs at least 4 bytes", data, context);
            return;
        }
        uint8_t version = view_.u8(data);
        if (version != 1 && version != 2) {
            add(Code::DataspaceTruncated, Severity::Error,
                "unsupported dataspace message version " + decimal(version),
                data, context);
            return;
        }
        uint64_t dimsStart;
        uint32_t rank;
        uint8_t flags;
        if (version == 1) {
            rank = view_.u8(data + 1);
            flags = view_.u8(data + 2);
            dimsStart = data + 4;
        } else {
            // Version 2 adds a dataspace class byte before rank/flags.
            rank = view_.u8(data + 2);
            flags = view_.u8(data + 3);
            dimsStart = data + 5;
        }
        analysis.hasDataspace = true;
        analysis.dataspaceVersion = version;
        analysis.rank = rank;

        if (rank > config_.maxDataspaceRank) {
            add(Code::DataspaceRankTooLarge, Severity::Error,
                "dataspace rank " + decimal(rank) + " exceeds safety limit " +
                    decimal(config_.maxDataspaceRank),
                data + 1, context);
            return;
        }
        uint64_t needed = static_cast<uint64_t>(rank) * lengthSize_;
        if ((flags & 0x01u) != 0) {
            needed += static_cast<uint64_t>(rank) * lengthSize_;  // maxima
        }
        if (!view_.ok(dimsStart, needed) ||
            static_cast<uint64_t>(length) < dimsStart - data + needed) {
            add(Code::DataspaceTruncated, Severity::Error,
                "dataspace dimension array exceeds message data", data, context);
            return;
        }

        uint64_t product = 1;
        bool overflow = false;
        analysis.dims.clear();
        analysis.dims.reserve(rank);
        for (uint32_t i = 0; i < rank; ++i) {
            uint64_t dimension = view_.readWidth(dimsStart +
                static_cast<uint64_t>(i) * lengthSize_, lengthSize_);
            analysis.dims.push_back(dimension);
            uint64_t multiplied = 0;
            if (checkedMul(product, dimension, multiplied)) {
                overflow = true;
                add(Code::DataspaceProductOverflow, Severity::Critical,
                    "dataspace dimension product wraps 64 bits at dimension " +
                        decimal(i) + " (dim=" + hex64(dimension) + ")",
                    dimsStart + static_cast<uint64_t>(i) * lengthSize_, context);
            }
            product = multiplied;
        }
        analysis.product = product;
        analysis.productOverflow = overflow;
        if (!overflow && product > config_.maxDataspaceElements) {
            add(Code::DataspaceProductTooLarge, Severity::Warning,
                "dataspace element count " + decimal(product) +
                    " exceeds policy cap " +
                    decimal(config_.maxDataspaceElements),
                data, context);
        }
    }

    void parseDatatypeMessage(uint64_t data, uint32_t length,
                              OhAnalysis& analysis, const std::string& context) {
        if (length < 6 || !view_.ok(data, 6)) {
            add(Code::DatatypeSizeInvalid, Severity::Error,
                "datatype message truncated", data, context);
            return;
        }
        uint32_t size = view_.u32(data + 2);
        if (size == 0) {
            add(Code::DatatypeSizeInvalid, Severity::Error,
                "datatype element size is zero", data + 2, context);
            return;
        }
        analysis.hasDatatype = true;
        analysis.typeSize = size;
    }

    void parseLayoutMessage(uint64_t data, uint32_t length,
                            OhAnalysis& analysis, const std::string& context) {
        if (length < 2 || !view_.ok(data, 2)) {
            add(Code::MessageDataTruncated, Severity::Error,
                "data layout message truncated", data, context);
            return;
        }
        uint8_t version = view_.u8(data);
        uint8_t layoutClass = view_.u8(data + 1);
        analysis.hasLayout = true;
        analysis.layoutVersion = version;
        analysis.layoutClass = layoutClass;
        if (version != 3 && version != 4) {
            // v1/v2 layout encodings predate the chunk-index fields used by
            // the threshold checks; the message chain itself is still validated.
            return;
        }
        if (layoutClass != 1) {
            return;  // contiguous / compact / virtual: no chunk block to size
        }
        if (length < 4 || !view_.ok(data, 4)) {
            add(Code::MessageDataTruncated, Severity::Error,
                "chunked layout header truncated", data, context);
            return;
        }
        uint8_t rank = view_.u8(data + 2);
        uint8_t indexType = view_.u8(data + 3);
        uint64_t p = data + 4;
        uint64_t dimsBytes = static_cast<uint64_t>(rank) * lengthSize_;
        if (dimsBytes > static_cast<uint64_t>(length) - 4 ||
            !view_.ok(p, dimsBytes)) {
            add(Code::MessageDataTruncated, Severity::Error,
                "chunk dimension array truncated", p, context);
            return;
        }
        analysis.chunkRank = rank;
        analysis.chunkIndexType = indexType;
        analysis.chunkDims.clear();
        analysis.chunkDims.reserve(rank);
        uint64_t chunkProduct = 1;
        bool chunkOverflow = false;
        for (uint32_t i = 0; i < rank; ++i) {
            uint64_t dim = view_.readWidth(p + static_cast<uint64_t>(i) * lengthSize_,
                                           lengthSize_);
            analysis.chunkDims.push_back(dim);
            uint64_t multiplied = 0;
            if (checkedMul(chunkProduct, dim, multiplied)) {
                chunkOverflow = true;
            }
            chunkProduct = multiplied;
        }
        if (chunkOverflow) {
            add(Code::ChunkDimsOverflow, Severity::Critical,
                "chunk dimension product wraps 64 bits", p, context);
            analysis.chunkDims.clear();
        }
        p += dimsBytes;
        if (indexType == 1 || indexType == 2) {
            if (static_cast<uint64_t>(length) < (p - data) + offsetSize_ ||
                !view_.ok(p, offsetSize_)) {
                add(Code::MessageDataTruncated, Severity::Error,
                    "chunk index address truncated", p, context);
                return;
            }
            analysis.chunkIndexAddress = view_.readWidth(p, offsetSize_);
        } else {
            add(Code::UnsupportedChunkIndex, Severity::Warning,
                "chunk layout declares unsupported index type " +
                    decimal(indexType),
                data + 3, context);
        }
    }

    void parseFilterPipelineMessage(uint64_t data, uint32_t length,
                                     OhAnalysis& analysis,
                                     const std::string& context) {
        if (length < 2 || !view_.ok(data, 2)) {
            add(Code::FilterPipelineTruncated, Severity::Error,
                "filter pipeline message truncated", data, context);
            return;
        }
        uint8_t version = view_.u8(data);
        uint8_t filterCount = view_.u8(data + 1);
        analysis.hasFilterPipeline = true;
        (void)version;
        if (filterCount > config_.maxFilters) {
            add(Code::FilterCountTooLarge, Severity::Error,
                "filter pipeline declares " + decimal(filterCount) +
                    " filters (limit " + decimal(config_.maxFilters) + ")",
                data + 1, context);
        }
        uint64_t p = data + 2;
        uint32_t parsed = 0;
        uint32_t limit = std::min<uint32_t>(filterCount, config_.maxFilters);
        for (uint32_t i = 0; i < limit; ++i) {
            if (!view_.ok(p, 6) || static_cast<uint64_t>(length) < p - data + 6) {
                add(Code::FilterPipelineTruncated, Severity::Error,
                    "filter header " + decimal(i) + " truncated", p, context);
                return;
            }
            FilterInfo filter;
            filter.id = view_.u16(p);
            filter.flags = view_.u16(p + 2);
            uint16_t valueCount = view_.u16(p + 4);
            p += 6;
            if (valueCount > config_.maxFilterValues) {
                add(Code::FilterCountTooLarge, Severity::Error,
                    "filter " + decimal(filter.id) + " declares " +
                        decimal(valueCount) + " client values (limit " +
                        decimal(config_.maxFilterValues) + ")",
                    p + 4, context);
                return;
            }
            uint64_t valuesBytes = static_cast<uint64_t>(valueCount) * 4;
            if (!view_.ok(p, valuesBytes) ||
                static_cast<uint64_t>(length) < p - data + valuesBytes) {
                add(Code::FilterPipelineTruncated, Severity::Error,
                    "filter " + decimal(filter.id) + " client values truncated",
                    p, context);
                return;
            }
            for (uint16_t j = 0; j < valueCount; ++j) {
                filter.values.push_back(view_.u32(p + static_cast<uint64_t>(j) * 4));
            }
            p += valuesBytes;
            ++parsed;
            analysis.filters.push_back(std::move(filter));
            if (filter.id != FILTER_DEFLATE && filter.id != 2 /*shuffle*/ &&
                filter.id != 3 /*fletcher32*/ && filter.id != FILTER_SZIP &&
                filter.id != FILTER_NBIT && filter.id != FILTER_SCALEOFFSET) {
                add(Code::UnknownFilter, Severity::Info,
                    "filter pipeline uses non-standard/unknown filter id " +
                        decimal(filter.id) + "; service must verify support",
                    data, context);
            }
        }
        (void)parsed;
    }

    bool pipelineHasCompression(const OhAnalysis& analysis) const {
        for (const FilterInfo& filter : analysis.filters) {
            if (filter.id == FILTER_DEFLATE || filter.id == FILTER_SZIP ||
                filter.id == FILTER_NBIT || filter.id == FILTER_SCALEOFFSET) {
                return true;
            }
        }
        return false;
    }

    void analyzeChunkedDataset(const OhAnalysis& analysis,
                               const std::string& context) {
        ++report_.stats.datasetsInspected;
        if (analysis.chunkDims.empty()) {
            return;  // chunk dimension overflow already reported
        }
        uint64_t chunkElements = 1;
        bool overflow = false;
        for (uint64_t dim : analysis.chunkDims) {
            uint64_t multiplied = 0;
            if (checkedMul(chunkElements, dim, multiplied)) {
                overflow = true;
            }
            chunkElements = multiplied;
        }
        uint64_t elementSize = analysis.hasDatatype && analysis.typeSize != 0
                                   ? analysis.typeSize
                                   : 1;
        uint64_t logicalBytes = 0;
        bool bytesOverflow = checkedMul(chunkElements, elementSize, logicalBytes);
        if (overflow || bytesOverflow) {
            add(Code::ChunkDimsOverflow, Severity::Critical,
                "logical chunk size computation wraps 64 bits "
                "(elements=" + decimal(chunkElements) +
                ", elementSize=" + decimal(elementSize) + ")",
                0, context);
            return;
        }
        if (logicalBytes > config_.maxChunkLogicalBytes) {
            add(Code::ChunkLogicalBlockTooLarge, Severity::Error,
                "logical chunk block size " + decimal(logicalBytes) +
                    " bytes exceeds safety threshold " +
                    decimal(config_.maxChunkLogicalBytes) + " bytes",
                0, context);
        }
        bool compression = analysis.hasFilterPipeline &&
                           pipelineHasCompression(analysis);

        TreeWalkOptions options;
        options.kind = TreeKind::Chunk;
        options.rank = analysis.chunkRank;
        options.typeSize = static_cast<uint32_t>(elementSize);
        options.logicalChunkBytes = logicalBytes;
        options.hasCompressionFilter = compression;
        options.context = context + "/chunk-index";

        if (analysis.chunkIndexType == 1) {
            std::vector<uint64_t> path;
            walkBTreeV1(analysis.chunkIndexAddress, options, path);
        } else if (analysis.chunkIndexType == 2) {
            validateV2BTree(analysis.chunkIndexAddress,
                            context + "/chunk-index-v2");
        }
    }

    // ---- local heap ------------------------------------------------------

    void validateGroupStab(uint64_t btreeAddress, uint64_t heapAddress,
                            const std::string& context) {
        HeapRegion region;
        if (!validateLocalHeap(heapAddress, context, region)) {
            region.start = 0;
            region.size = 0;
        }
        TreeWalkOptions options;
        options.kind = TreeKind::Group;
        options.heap = region.size != 0 ? &region : nullptr;
        options.context = context + "/btree";
        std::vector<uint64_t> path;
        walkBTreeV1(btreeAddress, options, path);
    }

    bool validateLocalHeap(uint64_t address, const std::string& context,
                          HeapRegion& region) {
        if (!view_.ok(address, 8)) {
            add(Code::LocalHeapTruncated, Severity::Error,
                "local heap header outside file", address, context);
            return false;
        }
        if (std::memcmp(view_.data + address, "HEAP", 4) != 0) {
            add(Code::LocalHeapMagicInvalid, Severity::Error,
                "expected local heap magic 'HEAP' at " + hex64(address),
                address, context);
            return false;
        }
        uint8_t version = view_.u8(address + 4);
        if (version != 0) {
            add(Code::LocalHeapMagicInvalid, Severity::Error,
                "unsupported local heap version " + decimal(version),
                address + 4, context);
            return false;
        }
        unsigned headerLength = 8 + 2 * lengthSize_ + offsetSize_;
        if (!view_.ok(address, headerLength)) {
            add(Code::LocalHeapTruncated, Severity::Error,
                "local heap header requires " + decimal(headerLength) +
                    " bytes", address, context);
            return false;
        }
        uint64_t dataSize = view_.readWidth(address + 8, lengthSize_);
        uint64_t freeHead = view_.readWidth(address + 8 + lengthSize_,
                                           lengthSize_);
        uint64_t dataAddress = view_.readWidth(
            address + 8 + 2 * lengthSize_, offsetSize_);
        ++report_.stats.heapNodesVisited;

        uint64_t segmentStart = dataAddress;
        if (isUndef(segmentStart, offsetSize_) ||
            !view_.ok(segmentStart, dataSize)) {
            uint64_t fallback = address + headerLength;
            if (view_.ok(fallback, dataSize)) {
                segmentStart = fallback;
            } else {
                add(Code::LocalHeapPointerOutOfBounds, Severity::Error,
                    "local heap data segment [addr=" + hex64(dataAddress) +
                        ", size=" + decimal(dataSize) + "] is outside file",
                    address + 8 + 2 * lengthSize_, context);
                return false;
            }
        }
        region.start = segmentStart;
        region.size = dataSize;

        // Walk the free-list chain (nodes live inside the data segment).
        uint64_t nullOffset = undefMask(lengthSize_);
        if (freeHead == nullOffset) {
            return true;
        }
        if (freeHead >= dataSize) {
            add(Code::LocalHeapPointerOutOfBounds, Severity::Error,
                "local heap free-list head offset " + decimal(freeHead) +
                    " exceeds data segment size " + decimal(dataSize),
                address + 8 + lengthSize_, context);
            return true;
        }
        std::unordered_set<uint64_t> seen;
        uint64_t current = freeHead;
        uint64_t steps = 0;
        while (current != nullOffset) {
            if (++steps > config_.maxHeapFreeNodes) {
                add(Code::LocalHeapPointerOutOfBounds, Severity::Error,
                    "local heap free-list walk budget exceeded",
                    segmentStart + current, context);
                break;
            }
            if (current >= dataSize) {
                add(Code::LocalHeapPointerOutOfBounds, Severity::Error,
                    "local heap free-block offset " + decimal(current) +
                        " outside data segment", segmentStart + current, context);
                break;
            }
            if (!seen.insert(current).second) {
                add(Code::LocalHeapFreeListCycle, Severity::Critical,
                    "local heap free-list cycle at segment offset " +
                        decimal(current),
                    segmentStart + current, context);
                break;
            }
            uint64_t nodeAddress = segmentStart + current;
            if (!view_.ok(nodeAddress, 2 * lengthSize_)) {
                add(Code::LocalHeapTruncated, Severity::Error,
                    "local heap free-block header truncated", nodeAddress, context);
                break;
            }
            uint64_t blockSize = view_.readWidth(nodeAddress, lengthSize_);
            uint64_t nextOffset = view_.readWidth(nodeAddress + lengthSize_,
                                                  lengthSize_);
            if (blockSize < static_cast<uint64_t>(2) * lengthSize_ ||
                current + blockSize > dataSize) {
                add(Code::LocalHeapPointerOutOfBounds, Severity::Error,
                    "local heap free-block size " + decimal(blockSize) +
                        " is inconsistent at offset " + decimal(current),
                    nodeAddress, context);
                break;
            }
            if (nextOffset == nullOffset) {
                break;
            }
            if (nextOffset >= dataSize) {
                add(Code::LocalHeapPointerOutOfBounds, Severity::Error,
                    "local heap free-list next offset " + decimal(nextOffset) +
                        " outside data segment",
                    nodeAddress + lengthSize_, context);
                break;
            }
            current = nextOffset;
        }
        return true;
    }

    // ---- v1 B-tree ------------------------------------------------------

    void checkSiblingPointer(uint64_t pointer, uint64_t nodeAddress,
                             const std::string& context) {
        if (isUndef(pointer, offsetSize_)) {
            return;
        }
        if (!view_.ok(pointer, 4)) {
            add(Code::BTreePointerOutOfBounds, Severity::Critical,
                "B-tree sibling pointer " + hex64(pointer) +
                    " from node " + hex64(nodeAddress) + " is outside file",
                nodeAddress, context);
            return;
        }
        if (std::memcmp(view_.data + pointer, "TREE", 4) != 0) {
            add(Code::BTreeMagicInvalid, Severity::Error,
                "B-tree sibling target " + hex64(pointer) +
                    " does not start with 'TREE'",
                pointer, context);
        }
    }

    void walkSiblingChain(uint64_t startRight, uint64_t nodeAddress,
                          const std::string& context) {
        uint64_t current = startRight;
        std::unordered_set<uint64_t> seen;
        uint32_t steps = 0;
        while (!isUndef(current, offsetSize_)) {
            if (++steps > config_.maxBTreeNodes) {
                add(Code::BTreeDepthExceeded, Severity::Error,
                    "B-tree sibling chain budget exceeded", current, context);
                return;
            }
            if (!seen.insert(current).second) {
                add(Code::BTreeCycle, Severity::Critical,
                    "B-tree sibling chain cycle at " + hex64(current),
                    current, context);
                return;
            }
            checkSiblingPointer(current, nodeAddress, context);
            if (!view_.ok(current, 8 + 2 * offsetSize_)) {
                return;
            }
            current = view_.readWidth(current + 8 + offsetSize_, offsetSize_);
            nodeAddress = current;
        }
    }

    void walkBTreeV1(uint64_t address, const TreeWalkOptions& options,
                     std::vector<uint64_t>& path) {
        if (report_.stats.btreeNodesVisited >= config_.maxBTreeNodes) {
            add(Code::HierarchyBudgetExceeded, Severity::Error,
                "B-tree node visit budget (" +
                    decimal(config_.maxBTreeNodes) + ") exceeded",
                address, options.context);
            return;
        }
        if (path.size() >= config_.maxBTreeDepth) {
            add(Code::BTreeDepthExceeded, Severity::Error,
                "B-tree descent depth exceeds " +
                    decimal(config_.maxBTreeDepth),
                address, options.context);
            return;
        }
        if (std::find(path.begin(), path.end(), address) != path.end()) {
            add(Code::BTreeCycle, Severity::Critical,
                "v1 B-tree ancestor cycle detected at node " + hex64(address),
                address, options.context);
            return;
        }
        unsigned headerLength = 8 + 2 * offsetSize_;
        if (!view_.ok(address, headerLength)) {
            add(Code::BTreeNodeTruncated, Severity::Error,
                "v1 B-tree node header requires " + decimal(headerLength) +
                    " bytes", address, options.context);
            return;
        }
        if (std::memcmp(view_.data + address, "TREE", 4) != 0) {
            add(Code::BTreeMagicInvalid, Severity::Error,
                "expected v1 B-tree magic 'TREE' at " + hex64(address) +
                    " (found " +
                    [&] {
                        std::string m;
                        for (unsigned i = 0; i < 4 && view_.ok(address + i, 1); ++i)
                            m.push_back(static_cast<char>(view_.u8(address + i)));
                        return m;
                    }() + ")",
                address, options.context);
            return;
        }
        ++report_.stats.btreeNodesVisited;
        path.push_back(address);

        uint8_t nodeType = view_.u8(address + 4);
        uint8_t level = view_.u8(address + 5);
        uint16_t entryCount = view_.u16(address + 6);
        uint64_t leftSibling = view_.readWidth(address + 8, offsetSize_);
        uint64_t rightSibling = view_.readWidth(address + 8 + offsetSize_,
                                                offsetSize_);
        (void)nodeType;
        if (entryCount > config_.maxBTreeEntriesPerNode) {
            add(Code::BTreeEntryCountExceeded, Severity::Error,
                "B-tree node declares " + decimal(entryCount) +
                    " entries (limit " +
                    decimal(config_.maxBTreeEntriesPerNode) + ")",
                address + 6, options.context);
        }
        checkSiblingPointer(leftSibling, address, options.context);
        walkSiblingChain(rightSibling, address, options.context);

        uint64_t body = address + headerLength;
        if (level == 0) {
            if (options.kind == TreeKind::Group) {
                parseGroupLeafEntries(body, entryCount, options);
            } else {
                parseChunkLeafRecords(body, entryCount, options);
            }
            path.pop_back();
            return;
        }

        uint64_t keyBytesPerEntry = options.kind == TreeKind::Group
                                        ? static_cast<uint64_t>(lengthSize_)
                                        : static_cast<uint64_t>(options.rank) *
                                              lengthSize_;
        uint64_t keysLength = static_cast<uint64_t>(entryCount) * keyBytesPerEntry;
        if (!view_.ok(body, keysLength)) {
            add(Code::BTreeNodeTruncated, Severity::Error,
                "internal B-tree key array exceeds file", body, options.context);
            path.pop_back();
            return;
        }
        uint64_t childArray = body + keysLength;
        for (uint32_t i = 0; i <= entryCount; ++i) {
            uint64_t pointerOffset =
                childArray + static_cast<uint64_t>(i) * offsetSize_;
            if (!view_.ok(pointerOffset, offsetSize_)) {
                add(Code::BTreeNodeTruncated, Severity::Error,
                    "child pointer " + decimal(i) + " truncated",
                    pointerOffset, options.context);
                break;
            }
            uint64_t child = view_.readWidth(pointerOffset, offsetSize_);
            if (isUndef(child, offsetSize_)) {
                continue;
            }
            if (!view_.ok(child, 4)) {
                add(Code::BTreePointerOutOfBounds, Severity::Critical,
                    "B-tree child pointer " + hex64(child) +
                        " (entry " + decimal(i) + ") is outside file",
                    pointerOffset, options.context);
                continue;
            }
            if (std::memcmp(view_.data + child, "TREE", 4) != 0) {
                add(Code::BTreeMagicInvalid, Severity::Error,
                    "B-tree child target " + hex64(child) +
                        " does not start with 'TREE'",
                    child, options.context);
                continue;
            }
            walkBTreeV1(child, options, path);
        }
        path.pop_back();
    }

    void parseGroupLeafEntries(uint64_t body, uint16_t entryCount,
                               const TreeWalkOptions& options) {
        const uint64_t entrySize =
            static_cast<uint64_t>(lengthSize_) + offsetSize_ + 24;
        for (uint32_t i = 0; i < entryCount; ++i) {
            uint64_t entry = body + static_cast<uint64_t>(i) * entrySize;
            if (!view_.ok(entry, entrySize)) {
                add(Code::BTreeNodeTruncated, Severity::Error,
                    "symbol table entry " + decimal(i) + " truncated",
                    entry, options.context);
                return;
            }
            uint64_t nameOffset = view_.readWidth(entry, lengthSize_);
            uint64_t objectHeader =
                view_.readWidth(entry + lengthSize_, offsetSize_);
            uint32_t cacheType = view_.u32(entry + lengthSize_ + offsetSize_);
            uint64_t scratch = entry + lengthSize_ + offsetSize_ + 8;
            uint64_t scratchBTree = view_.readWidth(scratch, offsetSize_);
            uint64_t scratchHeap = view_.readWidth(scratch + offsetSize_,
                                                  offsetSize_);
            if (options.heap != nullptr) {
                if (isUndef(nameOffset, lengthSize_) ||
                    nameOffset >= options.heap->size) {
                    add(Code::LocalHeapPointerOutOfBounds, Severity::Error,
                        "symbol table entry link-name offset " +
                            decimal(nameOffset) +
                            " outside local heap segment size " +
                            decimal(options.heap->size),
                        entry, options.context);
                }
            }
            if (!isUndef(objectHeader, offsetSize_)) {
                enqueueOh(objectHeader,
                         options.context + "/symbol-entry[" + decimal(i) + "]");
            }
            if (cacheType == 1) {
                validateGroupStab(scratchBTree, scratchHeap,
                                  options.context + "/cached-group[" +
                                      decimal(i) + "]");
            }
        }
    }

    void parseChunkLeafRecords(uint64_t body, uint16_t entryCount,
                               const TreeWalkOptions& options) {
        const uint64_t recordSize =
            offsetSize_ + lengthSize_ + 4 +
            static_cast<uint64_t>(options.rank) * lengthSize_;
        for (uint32_t i = 0; i < entryCount; ++i) {
            uint64_t record = body + static_cast<uint64_t>(i) * recordSize;
            if (!view_.ok(record, recordSize)) {
                add(Code::ChunkRecordTruncated, Severity::Error,
                    "chunk record " + decimal(i) + " truncated",
                    record, options.context);
                return;
            }
            uint64_t chunkAddress = view_.readWidth(record, offsetSize_);
            uint64_t storedSize =
                view_.readWidth(record + offsetSize_, lengthSize_);
            ++report_.stats.chunkRecordsInspected;

            if (storedSize != 0) {
                if (!view_.ok(chunkAddress, storedSize)) {
                    add(Code::ChunkDataOutOfBounds, Severity::Critical,
                        "chunk data [address=" + hex64(chunkAddress) +
                            ", storedSize=" + decimal(storedSize) +
                            "] outside file",
                        record, options.context);
                }
            } else if (options.hasCompressionFilter) {
                add(Code::CompressionRatioInvalid, Severity::Critical,
                    "chunk record declares zero stored size while the dataset "
                    "uses a compression filter",
                    record, options.context);
            }

            if (options.logicalChunkBytes > 0 && storedSize != 0) {
                long double ratio =
                    static_cast<long double>(options.logicalChunkBytes) /
                    static_cast<long double>(storedSize);
                if (ratio > static_cast<long double>(config_.maxCompressionRatio)) {
                    add(Code::CompressionRatioExceeded, Severity::Error,
                        "declared compression ratio " +
                            [&] {
                                std::ostringstream oss;
                                oss.setf(std::ios::fixed);
                                oss.precision(1);
                                oss << ratio;
                                return oss.str();
                            }() +
                            " (logical=" + decimal(options.logicalChunkBytes) +
                            ", stored=" + decimal(storedSize) +
                            ") exceeds threshold " +
                            std::to_string(config_.maxCompressionRatio),
                        record, options.context);
                }
            }
        }
    }

    // ---- v2 B-tree (magic-anchored pointer graph) -----------------------

    void validateV2BTree(uint64_t seed, const std::string& context) {
        std::vector<uint64_t> path;
        std::unordered_set<uint64_t> globalSeen;
        walkV2Node(seed, context, path, globalSeen, 0);
    }

    void walkV2Node(uint64_t address, const std::string& context,
                    std::vector<uint64_t>& path,
                    std::unordered_set<uint64_t>& globalSeen,
                    uint64_t nodeSizeHint) {
        if (report_.stats.btreeNodesVisited >= config_.maxBTreeNodes) {
            add(Code::HierarchyBudgetExceeded, Severity::Error,
                "v2 B-tree node budget exceeded", address, context);
            return;
        }
        if (path.size() >= config_.maxBTreeDepth) {
            add(Code::BTreeDepthExceeded, Severity::Error,
                "v2 B-tree descent depth exceeds " +
                    decimal(config_.maxBTreeDepth),
                address, context);
            return;
        }
        if (std::find(path.begin(), path.end(), address) != path.end()) {
            add(Code::BTreeCycle, Severity::Critical,
                "v2 B-tree ancestor cycle detected at node " + hex64(address),
                address, context);
            return;
        }
        if (!view_.ok(address, 4)) {
            add(Code::BTreePointerOutOfBounds, Severity::Critical,
                "v2 B-tree node address " + hex64(address) +
                    " is outside file",
                address, context);
            return;
        }
        char magic[4];
        std::memcpy(magic, view_.data + address, 4);
        bool isHeader = std::memcmp(magic, "BTHD", 4) == 0;
        bool isInternal = std::memcmp(magic, "BTIN", 4) == 0;
        bool isLeaf = std::memcmp(magic, "BTLF", 4) == 0;
        if (!isHeader && !isInternal && !isLeaf) {
            add(Code::V2BTreeHeaderInvalid, Severity::Error,
                "expected v2 B-tree magic BTHD/BTIN/BTLF at " +
                    hex64(address) + " (found '" +
                    std::string(magic, 4) + "')",
                address, context);
            return;
        }
        ++report_.stats.btreeNodesVisited;
        path.push_back(address);
        globalSeen.insert(address);

        uint64_t window = nodeSizeHint;
        if (isHeader) {
            if (view_.ok(address + 6, 4)) {
                uint32_t declaredNodeSize = view_.u32(address + 6);
                if (declaredNodeSize >= 16 && declaredNodeSize <= (1u << 20)) {
                    window = declaredNodeSize;
                }
            }
            if (window == 0) {
                window = 128;  // header itself is small; root pointer lives here
            }
        } else if (window == 0) {
            window = 65536;  // node size is carried by the BTHD header
        }
        uint64_t available = view_.size - address;
        if (window > available) {
            window = available;
        }

        std::unordered_set<uint64_t> edges;
        std::unordered_map<uint64_t, uint64_t> wildPointers;
        for (uint64_t q = address; q + offsetSize_ <= address + window; ++q) {
            uint64_t candidate = view_.readWidth(q, offsetSize_);
            if (isUndef(candidate, offsetSize_) || candidate == 0) {
                continue;
            }
            if (!view_.ok(candidate, 4)) {
                if (candidate > view_.size && q + offsetSize_ <= address + window) {
                    wildPointers.emplace(candidate, q);
                }
                continue;
            }
            char targetMagic[4];
            std::memcpy(targetMagic, view_.data + candidate, 4);
            if (std::memcmp(targetMagic, "BTIN", 4) == 0 ||
                std::memcmp(targetMagic, "BTLF", 4) == 0 ||
                std::memcmp(targetMagic, "BTHD", 4) == 0) {
                edges.insert(candidate);
            }
        }
        for (const auto& wild : wildPointers) {
            add(Code::BTreePointerOutOfBounds, Severity::Critical,
                "v2 B-tree pointer " + hex64(wild.first) +
                    " at node+" + decimal(wild.second - address) +
                    " is outside file",
                wild.second, context);
        }
        for (uint64_t edge : edges) {
            if (globalSeen.count(edge) != 0 &&
                std::find(path.begin(), path.end(), edge) == path.end()) {
                continue;
            }
            walkV2Node(edge, context + "/v2-edge@" + hex64(edge), path,
                       globalSeen, isHeader ? window : nodeSizeHint);
        }
        path.pop_back();
    }
};

}  // namespace

// ---- public API ---------------------------------------------------------

AuditReport auditBuffer(const uint8_t* data, size_t size, const Config& config) {
    Auditor auditor(data, size, config);
    return auditor.run();
}

AuditReport auditBytes(const std::vector<uint8_t>& bytes, const Config& config) {
    return auditBuffer(bytes.empty() ? nullptr : bytes.data(), bytes.size(),
                      config);
}

AuditReport auditFile(const std::string& path, const Config& config) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        AuditReport report;
        report.accepted = false;
        report.findings.push_back(Finding{
            Code::IoError, Severity::Critical,
            "cannot open file: " + path, 0, "auditFile"});
        return report;
    }
    file.seekg(0, std::ios::end);
    std::streamoff length = file.tellg();
    if (length < 0) {
        AuditReport report;
        report.accepted = false;
        report.findings.push_back(Finding{
            Code::IoError, Severity::Critical, "cannot determine file size: " + path,
            0, "auditFile"});
        return report;
    }
    uint64_t fileSize = static_cast<uint64_t>(length);
    if (fileSize > config.maxFileBytes) {
        AuditReport report;
        report.fileSize = fileSize;
        report.accepted = false;
        report.findings.push_back(Finding{
            Code::FileTooLarge, Severity::Critical,
            "file size " + std::to_string(fileSize) + " exceeds audit cap " +
                std::to_string(config.maxFileBytes),
            0, "auditFile"});
        return report;
    }
    try {
        std::vector<uint8_t> bytes(static_cast<size_t>(fileSize));
        if (fileSize != 0) {
            file.seekg(0, std::ios::beg);
            file.read(reinterpret_cast<char*>(bytes.data()),
                      static_cast<std::streamsize>(fileSize));
            if (!file) {
                AuditReport report;
                report.fileSize = fileSize;
                report.accepted = false;
                report.findings.push_back(Finding{
                    Code::IoError, Severity::Critical,
                    "failed to read file: " + path, 0, "auditFile"});
                return report;
            }
        }
        return auditBytes(bytes, config);
    } catch (const std::bad_alloc&) {
        AuditReport report;
        report.fileSize = fileSize;
        report.accepted = false;
        report.findings.push_back(Finding{
            Code::FileTooLarge, Severity::Critical,
            "file image allocation failed (size=" + std::to_string(fileSize) +
                "); raise Config::maxFileBytes only if the service has capacity",
            0, "auditFile"});
        return report;
    }
}

int AuditReport::countSeverity(Severity severity) const {
    int count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == severity) {
            ++count;
        }
    }
    return count;
}

bool AuditReport::hasCode(Code code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return true;
        }
    }
    return false;
}

const Finding* AuditReport::first(Code code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

const char* codeName(Code code) {
    switch (code) {
        case Code::Ok: return "Ok";
        case Code::EmptyInput: return "EmptyInput";
        case Code::MagicNotFound: return "MagicNotFound";
        case Code::SuperblockTruncated: return "SuperblockTruncated";
        case Code::UnsupportedSuperblockVersion: return "UnsupportedSuperblockVersion";
        case Code::InvalidOffsetSize: return "InvalidOffsetSize";
        case Code::InvalidLengthSize: return "InvalidLengthSize";
        case Code::SuperblockAddressOutOfBounds: return "SuperblockAddressOutOfBounds";
        case Code::FileTooLarge: return "FileTooLarge";
        case Code::IoError: return "IoError";
        case Code::UserBlockDetected: return "UserBlockDetected";
        case Code::RootObjectHeaderMissing: return "RootObjectHeaderMissing";
        case Code::ObjectHeaderTruncated: return "ObjectHeaderTruncated";
        case Code::ObjectHeaderVersionUnsupported: return "ObjectHeaderVersionUnsupported";
        case Code::ObjectHeaderFlagsInvalid: return "ObjectHeaderFlagsInvalid";
        case Code::MessageHeaderTruncated: return "MessageHeaderTruncated";
        case Code::MessageDataTruncated: return "MessageDataTruncated";
        case Code::MessageChainBudgetExceeded: return "MessageChainBudgetExceeded";
        case Code::HierarchyBudgetExceeded: return "HierarchyBudgetExceeded";
        case Code::ContinuationOffsetOutOfBounds: return "ContinuationOffsetOutOfBounds";
        case Code::ContinuationLengthInvalid: return "ContinuationLengthInvalid";
        case Code::ContinuationCycle: return "ContinuationCycle";
        case Code::ContinuationDepthExceeded: return "ContinuationDepthExceeded";
        case Code::ContinuationBudgetExceeded: return "ContinuationBudgetExceeded";
        case Code::LocalHeapMagicInvalid: return "LocalHeapMagicInvalid";
        case Code::LocalHeapTruncated: return "LocalHeapTruncated";
        case Code::LocalHeapPointerOutOfBounds: return "LocalHeapPointerOutOfBounds";
        case Code::LocalHeapFreeListCycle: return "LocalHeapFreeListCycle";
        case Code::BTreeMagicInvalid: return "BTreeMagicInvalid";
        case Code::BTreeNodeTruncated: return "BTreeNodeTruncated";
        case Code::BTreePointerOutOfBounds: return "BTreePointerOutOfBounds";
        case Code::BTreeCycle: return "BTreeCycle";
        case Code::BTreeDepthExceeded: return "BTreeDepthExceeded";
        case Code::BTreeEntryCountExceeded: return "BTreeEntryCountExceeded";
        case Code::V2BTreeHeaderInvalid: return "V2BTreeHeaderInvalid";
        case Code::V2BTreeNodeInvalid: return "V2BTreeNodeInvalid";
        case Code::DataspaceTruncated: return "DataspaceTruncated";
        case Code::DataspaceRankTooLarge: return "DataspaceRankTooLarge";
        case Code::DataspaceProductOverflow: return "DataspaceProductOverflow";
        case Code::DataspaceProductTooLarge: return "DataspaceProductTooLarge";
        case Code::DatatypeSizeInvalid: return "DatatypeSizeInvalid";
        case Code::ChunkDimsOverflow: return "ChunkDimsOverflow";
        case Code::ChunkLogicalBlockTooLarge: return "ChunkLogicalBlockTooLarge";
        case Code::ChunkStoredSizeInvalid: return "ChunkStoredSizeInvalid";
        case Code::ChunkRecordTruncated: return "ChunkRecordTruncated";
        case Code::ChunkDataOutOfBounds: return "ChunkDataOutOfBounds";
        case Code::CompressionRatioExceeded: return "CompressionRatioExceeded";
        case Code::CompressionRatioInvalid: return "CompressionRatioInvalid";
        case Code::FilterPipelineTruncated: return "FilterPipelineTruncated";
        case Code::FilterCountTooLarge: return "FilterCountTooLarge";
        case Code::UnknownFilter: return "UnknownFilter";
        case Code::UnsupportedChunkIndex: return "UnsupportedChunkIndex";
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

std::string AuditReport::toText() const {
    std::ostringstream out;
    out << "HDF5 static audit report\n";
    out << "  accepted: " << (accepted ? "yes" : "NO") << "\n";
    out << "  file_size: " << fileSize << "\n";
    if (superblock.located) {
        out << "  superblock: magic=" << hex64(superblock.magicOffset)
            << " version=" << static_cast<unsigned>(superblock.version)
            << " offsetSize=" << static_cast<unsigned>(superblock.offsetSize)
            << " lengthSize=" << static_cast<unsigned>(superblock.lengthSize)
            << " rootOh=" << hex64(superblock.rootOhAddress) << "\n";
    } else {
        out << "  superblock: not located\n";
    }
    out << "  stats: messages=" << stats.messagesParsed
        << " objectHeaders=" << stats.objectHeadersVisited
        << " continuations=" << stats.continuationBlocksVisited
        << " btreeNodes=" << stats.btreeNodesVisited
        << " heapHeaders=" << stats.heapNodesVisited
        << " datasets=" << stats.datasetsInspected
        << " chunkRecords=" << stats.chunkRecordsInspected << "\n";
    out << "  findings: " << findings.size()
        << " (critical=" << countSeverity(Severity::Critical)
        << ", error=" << countSeverity(Severity::Error)
        << ", warning=" << countSeverity(Severity::Warning)
        << ", info=" << countSeverity(Severity::Info) << ")\n";
    for (const Finding& finding : findings) {
        out << "  [" << severityName(finding.severity) << "] "
            << codeName(finding.code);
        if (finding.offset != 0 || finding.code == Code::MagicNotFound) {
            out << " @ " << hex64(finding.offset);
        }
        if (!finding.context.empty()) {
            out << " <" << finding.context << ">";
        }
        out << " -- " << finding.message << "\n";
    }
    if (truncatedFindings) {
        out << "  note: finding report truncated at configured cap\n";
    }
    return out.str();
}

std::string AuditReport::toJson() const {
    std::ostringstream out;
    out << "{\n";
    out << "  \"accepted\": " << (accepted ? "true" : "false") << ",\n";
    out << "  \"truncated_findings\": "
        << (truncatedFindings ? "true" : "false") << ",\n";
    out << "  \"file_size\": " << fileSize << ",\n";
    out << "  \"superblock\": {\n";
    out << "    \"located\": " << (superblock.located ? "true" : "false") << ",\n";
    out << "    \"magic_offset\": " << superblock.magicOffset << ",\n";
    out << "    \"version\": " << static_cast<unsigned>(superblock.version)
        << ",\n";
    out << "    \"offset_size\": " << static_cast<unsigned>(superblock.offsetSize)
        << ",\n";
    out << "    \"length_size\": " << static_cast<unsigned>(superblock.lengthSize)
        << ",\n";
    out << "    \"root_oh_address\": " << superblock.rootOhAddress << ",\n";
    out << "    \"eof_address\": " << superblock.eofAddress << "\n";
    out << "  },\n";
    out << "  \"stats\": {\n";
    out << "    \"messages_parsed\": " << stats.messagesParsed << ",\n";
    out << "    \"object_headers_visited\": " << stats.objectHeadersVisited
        << ",\n";
    out << "    \"continuation_blocks_visited\": "
        << stats.continuationBlocksVisited << ",\n";
    out << "    \"btree_nodes_visited\": " << stats.btreeNodesVisited << ",\n";
    out << "    \"heap_headers_visited\": " << stats.heapNodesVisited << ",\n";
    out << "    \"datasets_inspected\": " << stats.datasetsInspected << ",\n";
    out << "    \"chunk_records_inspected\": " << stats.chunkRecordsInspected
        << "\n";
    out << "  },\n";
    out << "  \"counts\": {"
        << "\"critical\": " << countSeverity(Severity::Critical) << ", "
        << "\"error\": " << countSeverity(Severity::Error) << ", "
        << "\"warning\": " << countSeverity(Severity::Warning) << ", "
        << "\"info\": " << countSeverity(Severity::Info) << "},\n";
    out << "  \"findings\": [\n";
    for (size_t i = 0; i < findings.size(); ++i) {
        const Finding& f = findings[i];
        out << "    {\"code\": \"" << codeName(f.code) << "\", "
            << "\"severity\": \"" << severityName(f.severity) << "\", "
            << "\"offset\": " << f.offset << ", "
            << "\"context\": \"" << jsonEscape(f.context) << "\", "
            << "\"message\": \"" << jsonEscape(f.message) << "\"}";
        out << (i + 1 == findings.size() ? "\n" : ",\n");
    }
    out << "  ]\n";
    out << "}\n";
    return out.str();
}

}  // namespace hdf5audit
