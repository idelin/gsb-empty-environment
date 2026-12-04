#include "jffs2_analyzer.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace jffs2_audit {
namespace {

constexpr std::uint16_t kAccurateBit = 0x2000;
constexpr std::size_t kCommonHeaderSize = 12;
constexpr std::size_t kInodeHeaderSize = 64;
constexpr std::size_t kDirentHeaderSize = 40;

using CrcTable = std::array<std::uint32_t, 256>;

const CrcTable& crcTable() {
    static const CrcTable table = [] {
        CrcTable value{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t crc = i;
            for (unsigned bit = 0; bit < 8; ++bit) {
                crc = (crc & 1u) ? ((crc >> 1u) ^ 0xedb88320u) : (crc >> 1u);
            }
            value[i] = crc;
        }
        return value;
    }();
    return table;
}

std::size_t alignUp4(std::size_t value) {
    return (value + 3u) & ~static_cast<std::size_t>(3u);
}

std::uint16_t read16(const std::uint8_t* data, Endianness endianness) {
    if (endianness == Endianness::Little) {
        return static_cast<std::uint16_t>(data[0]) |
               static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8u);
    }
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[0]) << 8u) |
           static_cast<std::uint16_t>(data[1]);
}

std::uint32_t read32(const std::uint8_t* data, Endianness endianness) {
    if (endianness == Endianness::Little) {
        return static_cast<std::uint32_t>(data[0]) |
               (static_cast<std::uint32_t>(data[1]) << 8u) |
               (static_cast<std::uint32_t>(data[2]) << 16u) |
               (static_cast<std::uint32_t>(data[3]) << 24u);
    }
    return (static_cast<std::uint32_t>(data[0]) << 24u) |
           (static_cast<std::uint32_t>(data[1]) << 16u) |
           (static_cast<std::uint32_t>(data[2]) << 8u) |
           static_cast<std::uint32_t>(data[3]);
}

enum class NodeKind {
    Unknown,
    Dirent,
    Inode,
    CleanMarker,
    Padding,
    Summary,
    Xattr,
    Xref,
};

NodeKind classifyNode(std::uint16_t nodetype) {
    const std::uint16_t canonical =
        static_cast<std::uint16_t>(nodetype & static_cast<std::uint16_t>(~kAccurateBit));
    switch (canonical) {
        case 0xc001:
            return NodeKind::Dirent;
        case 0xc002:
            return NodeKind::Inode;
        case 0x0003:
            return NodeKind::CleanMarker;
        case 0x0004:
            return NodeKind::Padding;
        case 0x0006:
            return NodeKind::Summary;
        case 0xc008:
            return NodeKind::Xattr;
        case 0xc009:
            return NodeKind::Xref;
        default:
            return NodeKind::Unknown;
    }
}

std::size_t minimumNodeSize(NodeKind kind) {
    switch (kind) {
        case NodeKind::Dirent:
            return kDirentHeaderSize;
        case NodeKind::Inode:
            return kInodeHeaderSize;
        default:
            return kCommonHeaderSize;
    }
}

struct InodeAccum {
    bool seen = false;
    std::uint32_t ino = 0;
    std::uint32_t minVersion = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t maxVersion = 0;
    std::uint64_t totalDsize = 0;
    std::size_t fragmentCount = 0;
    std::size_t firstOffset = 0;
    bool reportedFragmentLimit = false;
    bool reportedDsizeLimit = false;
};

struct DirentRecord {
    std::uint32_t pino = 0;
    std::uint32_t ino = 0;
    std::uint32_t version = 0;
    std::uint16_t type = 0;
    std::size_t offset = 0;
    std::string name;
};

struct GraphEdge {
    std::uint32_t to = 0;
    std::uint32_t version = 0;
    std::size_t offset = 0;
};

class Analyzer {
public:
    Analyzer(const std::uint8_t* data, std::size_t size, const Config& config)
        : data_(data), size_(size), config_(config) {
        report_.imageSize = size;
        findingsLimit_ = std::max<std::size_t>(2, config_.maxFindings);
    }

    Report run() {
        scan();
        finalizeInodes();
        if (report_.analysisComplete) {
            detectDirentCycles();
        }
        report_.stats.inodeCount = inodeAccums_.size();
        report_.stats.direntCount = latestDirents_.size();
        if (!sawMagic_) {
            if (report_.stats.erasedBytes == size_) {
                report_.allErased = true;
            } else if (size_ > 0) {
                add(FindingCode::NoJffs2Node, Severity::Error, 0,
                    "no JFFS2 node magic was found in non-erased input");
            }
        }
        return std::move(report_);
    }

private:
    void add(FindingCode code, Severity severity, std::size_t offset, std::string detail,
             std::uint32_t ino = 0, std::uint32_t version = 0) {
        if (limitHit_) {
            return;
        }
        if (report_.findings.size() + 2 > findingsLimit_) {
            Finding limit{};
            limit.code = FindingCode::TooManyFindings;
            limit.severity = Severity::Error;
            limit.offset = offset;
            limit.detail = "finding limit reached; further checks were skipped";
            report_.findings.push_back(std::move(limit));
            report_.analysisComplete = false;
            limitHit_ = true;
            return;
        }
        Finding finding{};
        finding.code = code;
        finding.severity = severity;
        finding.offset = offset;
        finding.inode = ino;
        finding.version = version;
        finding.detail = std::move(detail);
        report_.findings.push_back(std::move(finding));
    }

    Endianness magicEndianAt(std::size_t pos) const {
        if (pos + 2 > size_) {
            return Endianness::Unknown;
        }
        if (data_[pos] == 0x85 && data_[pos + 1] == 0x19) {
            return Endianness::Little;
        }
        if (data_[pos] == 0x19 && data_[pos + 1] == 0x85) {
            return Endianness::Big;
        }
        return Endianness::Unknown;
    }

    void scan() {
        std::size_t pos = 0;
        bool inGarbage = false;
        bool mixedReported = false;

        while (pos < size_ && report_.analysisComplete) {
            if (data_[pos] == 0xff) {
                const std::size_t start = pos;
                while (pos < size_ && data_[pos] == 0xff) {
                    ++pos;
                }
                report_.stats.erasedBytes += pos - start;
                inGarbage = false;
                continue;
            }

            const Endianness nodeEndian = magicEndianAt(pos);
            if (nodeEndian == Endianness::Unknown) {
                if (!inGarbage) {
                    add(FindingCode::UnexpectedData, Severity::Warning, pos,
                        "non-erased bytes do not begin a JFFS2 node");
                    inGarbage = true;
                }
                ++pos;
                ++report_.stats.garbageBytes;
                continue;
            }

            inGarbage = false;
            sawMagic_ = true;
            if (report_.endianness == Endianness::Unknown) {
                report_.endianness = nodeEndian;
            } else if (report_.endianness != nodeEndian && !mixedReported) {
                add(FindingCode::MixedEndianness, Severity::Error, pos,
                    "image mixes little-endian and big-endian JFFS2 node magic");
                mixedReported = true;
            }

            if (size_ - pos < kCommonHeaderSize) {
                add(FindingCode::NodeTruncated, Severity::Error, pos,
                    "JFFS2 magic is present but the common header is truncated");
                break;
            }

            ++report_.stats.nodeCount;
            if (report_.stats.nodeCount > config_.maxNodes) {
                add(FindingCode::TooManyNodes, Severity::Error, pos,
                    "node count exceeds the configured limit");
                break;
            }

            const std::uint16_t nodetype = read16(data_ + pos + 2, nodeEndian);
            const std::uint32_t declaredTotlen = read32(data_ + pos + 4, nodeEndian);
            const std::uint32_t storedHeaderCrc = read32(data_ + pos + 8, nodeEndian);
            const NodeKind kind = classifyNode(nodetype);
            const bool accurate = (nodetype & kAccurateBit) != 0;

            const bool headerCrcOk =
                !config_.checkHeaderCrc || crc32Jffs2(data_ + pos, 8) == storedHeaderCrc;
            if (!headerCrcOk) {
                add(FindingCode::HeaderCrcMismatch, Severity::Error, pos,
                    "common header CRC does not match the first eight node bytes");
            }

            if (config_.requireNodeAlignment && (pos % 4u) != 0) {
                add(FindingCode::NodeStartUnaligned, Severity::Error, pos,
                    "JFFS2 node does not start on a four-byte boundary");
            }

            if ((declaredTotlen % 4u) != 0) {
                ++report_.stats.unalignedTotlenCount;
                if (config_.strictTotlenAlignment) {
                    add(FindingCode::NodeLengthUnaligned, Severity::Error, pos,
                        "raw node totlen is not four-byte aligned");
                }
            }

            const std::size_t minimum = minimumNodeSize(kind);
            const bool tooSmall = declaredTotlen < minimum;
            if (tooSmall) {
                add(FindingCode::NodeLengthTooSmall, Severity::Error, pos,
                    "node totlen is smaller than its header");
            }

            const std::size_t physicalLength = alignUp4(static_cast<std::size_t>(declaredTotlen));
            bool truncated = false;
            if (declaredTotlen > size_ - pos || physicalLength > size_ - pos) {
                truncated = true;
                add(FindingCode::NodeTruncated, Severity::Error, pos,
                    "node extends beyond the end of the supplied image");
            }

            if (truncated) {
                break;
            }

            if (!headerCrcOk || tooSmall) {
                std::size_t advance = tooSmall ? std::max(minimum, physicalLength) : physicalLength;
                if (advance == 0 || advance > size_ - pos) {
                    advance = 4;
                }
                pos += advance;
                continue;
            }

            const std::size_t physicalEnd = pos + physicalLength;
            if (config_.eraseBlockSize > 0) {
                const std::size_t withinBlock = pos % config_.eraseBlockSize;
                const std::size_t bytesToBoundary = config_.eraseBlockSize - withinBlock;
                std::size_t blockEnd = size_;
                if (bytesToBoundary <= size_ - pos) {
                    blockEnd = pos + bytesToBoundary;
                }
                if (physicalEnd > blockEnd) {
                    add(FindingCode::NodeCrossesEraseBlock, Severity::Error, pos,
                        "node crosses an erase block boundary");
                    pos = blockEnd > pos ? blockEnd : pos + 4;
                    continue;
                }
            }

            if (config_.detectNestedNodes) {
                scanNestedHeaders(pos, physicalEnd);
            }

            if (!accurate) {
                ++report_.stats.obsoleteNodeCount;
            }

            if (kind == NodeKind::CleanMarker) {
                ++report_.stats.cleanMarkerCount;
            }

            switch (kind) {
                case NodeKind::Inode:
                    parseInode(pos, declaredTotlen, nodeEndian, accurate);
                    break;
                case NodeKind::Dirent:
                    parseDirent(pos, declaredTotlen, nodeEndian, accurate);
                    break;
                case NodeKind::Unknown:
                    add(FindingCode::UnknownNodeType, Severity::Warning, pos,
                        "unrecognized JFFS2 nodetype " + std::to_string(nodetype));
                    break;
                case NodeKind::CleanMarker:
                case NodeKind::Padding:
                case NodeKind::Summary:
                case NodeKind::Xattr:
                case NodeKind::Xref:
                    break;
            }

            pos += physicalLength;
        }
    }

    void scanNestedHeaders(std::size_t begin, std::size_t end) {
        std::size_t pos = alignUp4(begin + 4);
        while (pos < end && pos + kCommonHeaderSize <= size_ && report_.analysisComplete) {
            const Endianness nestedEndian = magicEndianAt(pos);
            if (nestedEndian != Endianness::Unknown) {
                const std::uint32_t totlen = read32(data_ + pos + 4, nestedEndian);
                const std::uint32_t storedHeaderCrc = read32(data_ + pos + 8, nestedEndian);
                if (crc32Jffs2(data_ + pos, 8) == storedHeaderCrc && totlen >= kCommonHeaderSize &&
                    totlen <= size_ - pos) {
                    ++report_.stats.nestedNodeCount;
                    add(FindingCode::NodeOverlap, Severity::Error, pos,
                        "valid JFFS2 header found inside a node beginning at " +
                            std::to_string(begin));
                }
            }
            pos += 4;
        }
    }

    void parseInode(std::size_t pos, std::size_t totlen, Endianness endianness, bool accurate) {
        ++report_.stats.inodeNodeCount;

        const std::uint32_t ino = read32(data_ + pos + 12, endianness);
        const std::uint32_t version = read32(data_ + pos + 16, endianness);
        const std::uint32_t isize = read32(data_ + pos + 28, endianness);
        const std::uint32_t offset = read32(data_ + pos + 44, endianness);
        const std::uint32_t csize = read32(data_ + pos + 48, endianness);
        const std::uint32_t dsize = read32(data_ + pos + 52, endianness);
        const std::uint32_t storedDataCrc = read32(data_ + pos + 60, endianness);
        const std::size_t dataSpace = totlen - kInodeHeaderSize;

        if (csize > dataSpace) {
            add(FindingCode::InodeDataOutOfBounds, Severity::Error, pos,
                "inode csize exceeds the space remaining in the node", ino, version);
            return;
        }

        const std::size_t exactLength = kInodeHeaderSize + static_cast<std::size_t>(csize);
        if (totlen != exactLength && totlen != alignUp4(exactLength)) {
            add(FindingCode::NodeLengthUnaligned, Severity::Error, pos,
                "inode totlen does not match the header plus payload or its padded span", ino,
                version);
        }

        if (config_.checkDataCrc && csize > 0) {
            const std::uint32_t actualDataCrc = crc32Jffs2(data_ + pos + kInodeHeaderSize, csize);
            if (actualDataCrc != storedDataCrc) {
                add(FindingCode::InodeDataCrcMismatch, Severity::Error, pos,
                    "inode data CRC does not match the node payload", ino, version);
            }
        }

        const bool offsetOverflow =
            dsize != 0 && offset > std::numeric_limits<std::uint32_t>::max() - dsize;
        if (offsetOverflow) {
            add(FindingCode::InodeOffsetOverflow, Severity::Error, pos,
                "inode offset plus dsize wraps the 32-bit address space", ino, version);
        }

        if (config_.maxDsizePerNode > 0 && dsize > config_.maxDsizePerNode) {
            add(FindingCode::InodeDsizeTooLarge, Severity::Error, pos,
                "inode dsize exceeds the configured per-node limit", ino, version);
        }

        if (csize == 0 && config_.maxHoleSize > 0 && dsize > config_.maxHoleSize) {
            add(FindingCode::InodeHoleTooLarge, Severity::Error, pos,
                "inode hole size exceeds the configured limit", ino, version);
        }

        if (csize > 0 && config_.maxCompressionRatio > 0 &&
            static_cast<std::uint64_t>(dsize) >
                static_cast<std::uint64_t>(csize) * config_.maxCompressionRatio) {
            add(FindingCode::InodeCompressionRatio, Severity::Error, pos,
                "inode dsize/csize exceeds the configured compression ratio", ino, version);
        }

        if (!offsetOverflow && dsize > 0 &&
            static_cast<std::uint64_t>(offset) + dsize > isize) {
            add(FindingCode::InodeFragmentOutsideIsize, Severity::Warning, pos,
                "inode fragment ends beyond the isize declared by that node", ino, version);
        }

        if (!accurate) {
            return;
        }

        InodeAccum& accum = inodeAccums_[ino];
        if (!accum.seen) {
            accum.seen = true;
            accum.ino = ino;
            accum.minVersion = version;
            accum.maxVersion = version;
            accum.firstOffset = pos;
        }
        accum.minVersion = std::min(accum.minVersion, version);
        accum.maxVersion = std::max(accum.maxVersion, version);
        ++accum.fragmentCount;

        const std::uint64_t dsize64 = dsize;
        if (accum.totalDsize > std::numeric_limits<std::uint64_t>::max() - dsize64) {
            accum.totalDsize = std::numeric_limits<std::uint64_t>::max();
        } else {
            accum.totalDsize += dsize64;
        }

        if (config_.maxFragmentsPerInode > 0 &&
            accum.fragmentCount > config_.maxFragmentsPerInode && !accum.reportedFragmentLimit) {
            accum.reportedFragmentLimit = true;
            add(FindingCode::InodeTooManyFragments, Severity::Error, pos,
                "inode fragment count exceeds the configured limit", ino, version);
        }

        if (config_.maxTotalDsizePerInode > 0 &&
            accum.totalDsize > config_.maxTotalDsizePerInode && !accum.reportedDsizeLimit) {
            accum.reportedDsizeLimit = true;
            add(FindingCode::InodeTotalDecompressedTooLarge, Severity::Error, pos,
                "inode total dsize across versions exceeds the configured limit", ino, version);
        }
    }

    void parseDirent(std::size_t pos, std::size_t totlen, Endianness endianness, bool accurate) {
        ++report_.stats.direntNodeCount;

        const std::uint32_t pino = read32(data_ + pos + 12, endianness);
        const std::uint32_t version = read32(data_ + pos + 16, endianness);
        const std::uint32_t ino = read32(data_ + pos + 20, endianness);
        const std::size_t nameLength = data_[pos + 28];
        const std::uint16_t type = static_cast<std::uint16_t>(data_[pos + 29]);
        const std::uint32_t storedNodeCrc = read32(data_ + pos + 32, endianness);
        const std::uint32_t storedNameCrc = read32(data_ + pos + 36, endianness);
        const std::size_t nameSpace = totlen - kDirentHeaderSize;

        if (config_.checkDirentCrc && crc32Jffs2(data_ + pos, 32) != storedNodeCrc) {
            add(FindingCode::DirentNodeCrcMismatch, Severity::Error, pos,
                "dirent node CRC does not match the dirent header", ino, version);
        }

        if (nameLength > nameSpace) {
            add(FindingCode::DirentNameOutOfBounds, Severity::Error, pos,
                "dirent name length exceeds the node's totlen", ino, version);
            return;
        }

        const std::size_t exactLength = kDirentHeaderSize + nameLength;
        if (totlen != exactLength && totlen != alignUp4(exactLength)) {
            add(FindingCode::NodeLengthUnaligned, Severity::Error, pos,
                "dirent totlen does not match the header plus name or its padded span", ino,
                version);
        }

        if (config_.checkDirentCrc && nameLength > 0) {
            const std::uint32_t actualNameCrc =
                crc32Jffs2(data_ + pos + kDirentHeaderSize, nameLength);
            if (actualNameCrc != storedNameCrc) {
                add(FindingCode::DirentNameCrcMismatch, Severity::Error, pos,
                    "dirent name CRC does not match the stored name", ino, version);
            }
        }

        if (nameLength > config_.maxNameLength) {
            add(FindingCode::DirentNameTooLong, Severity::Error, pos,
                "dirent name exceeds the configured JFFS2 name limit", ino, version);
        }

        std::string name(reinterpret_cast<const char*>(data_ + pos + kDirentHeaderSize), nameLength);

        if (nameLength == 0) {
            add(FindingCode::DirentEmptyName, Severity::Error, pos,
                "dirent has an empty name", ino, version);
        }

        for (std::size_t i = 0; i < nameLength; ++i) {
            const unsigned char c = static_cast<unsigned char>(name[i]);
            const bool illegal = c == 0 || c == '/' || c == '\\' || c < 0x20 || c == 0x7f;
            if (illegal) {
                add(FindingCode::DirentIllegalPathCharacter, Severity::Error, pos,
                    "dirent name contains an illegal path byte at index " + std::to_string(i) +
                        " (value " + std::to_string(static_cast<unsigned>(c)) + ")",
                    ino, version);
                break;
            }
        }

        if (name == "." && pino != ino) {
            add(FindingCode::DirentDotMismatch, Severity::Warning, pos,
                "dirent named '.' has inconsistent pino and ino", ino, version);
        }

        if (!accurate) {
            return;
        }

        DirentRecord record{};
        record.pino = pino;
        record.ino = ino;
        record.version = version;
        record.type = type;
        record.offset = pos;
        record.name = std::move(name);

        const auto key = std::make_pair(pino, record.name);
        auto it = latestDirents_.find(key);
        if (it == latestDirents_.end() || version > it->second.version ||
            (version == it->second.version && pos >= it->second.offset)) {
            latestDirents_[key] = std::move(record);
        }
    }

    void finalizeInodes() {
        if (config_.maxVersionSpan == 0) {
            return;
        }
        for (const auto& entry : inodeAccums_) {
            const InodeAccum& accum = entry.second;
            if (!accum.seen) {
                continue;
            }
            const std::uint64_t span =
                static_cast<std::uint64_t>(accum.maxVersion) - accum.minVersion;
            if (span > config_.maxVersionSpan) {
                add(FindingCode::InodeVersionSpan, Severity::Error, accum.firstOffset,
                    "inode version span exceeds the configured limit", accum.ino,
                    accum.maxVersion);
            }
        }
    }

    void detectDirentCycles() {
        std::unordered_map<std::uint32_t, std::vector<GraphEdge>> adjacency;
        for (const auto& entry : latestDirents_) {
            const DirentRecord& record = entry.second;
            if (record.ino == 0 || record.name == "." || record.name == "..") {
                continue;
            }
            GraphEdge edge{};
            edge.to = record.ino;
            edge.version = record.version;
            edge.offset = record.offset;
            adjacency[record.pino].push_back(edge);
        }

        std::unordered_map<std::uint32_t, std::uint8_t> color;
        std::unordered_map<std::uint32_t, std::uint32_t> parent;

        struct Frame {
            std::uint32_t node = 0;
            std::size_t nextEdge = 0;
        };

        for (auto& start : adjacency) {
            if (color[start.first] != 0) {
                continue;
            }

            color[start.first] = 1;
            parent[start.first] = start.first;
            std::vector<Frame> stack;
            stack.push_back(Frame{start.first, 0});

            while (!stack.empty() && report_.analysisComplete) {
                Frame& frame = stack.back();
                const auto edgesIt = adjacency.find(frame.node);
                const std::size_t edgeCount =
                    edgesIt == adjacency.end() ? 0 : edgesIt->second.size();

                if (frame.nextEdge < edgeCount) {
                    const GraphEdge edge = edgesIt->second[frame.nextEdge++];
                    const std::uint8_t targetColor = color[edge.to];
                    if (targetColor == 0) {
                        color[edge.to] = 1;
                        parent[edge.to] = frame.node;
                        stack.push_back(Frame{edge.to, 0});
                        continue;
                    }
                    if (targetColor == 1) {
                        std::vector<std::uint32_t> cycle;
                        std::uint32_t node = frame.node;
                        cycle.push_back(node);
                        while (node != edge.to) {
                            const auto parentIt = parent.find(node);
                            if (parentIt == parent.end()) {
                                cycle.clear();
                                break;
                            }
                            node = parentIt->second;
                            cycle.push_back(node);
                        }
                        if (!cycle.empty()) {
                            std::reverse(cycle.begin(), cycle.end());
                            std::ostringstream text;
                            text << "dirent pino/ino cycle: ";
                            for (const std::uint32_t cycleNode : cycle) {
                                text << cycleNode << " -> ";
                            }
                            text << edge.to;
                            add(FindingCode::DirentCycle, Severity::Error, edge.offset,
                                text.str(), frame.node, edge.version);
                        }
                    }
                    continue;
                }

                color[frame.node] = 2;
                stack.pop_back();
            }
        }
    }

    const std::uint8_t* data_;
    std::size_t size_;
    const Config& config_;
    Report report_;
    std::size_t findingsLimit_ = 2;
    bool limitHit_ = false;
    bool sawMagic_ = false;
    std::map<std::uint32_t, InodeAccum> inodeAccums_;
    std::map<std::pair<std::uint32_t, std::string>, DirentRecord> latestDirents_;
};

}

std::uint32_t crc32Jffs2(const std::uint8_t* data, std::size_t size) noexcept {
    std::uint32_t crc = 0;
    const CrcTable& table = crcTable();
    for (std::size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ data[i]) & 0xffu] ^ (crc >> 8u);
    }
    return crc;
}

Report analyze(const std::uint8_t* data, std::size_t size, const Config& config) {
    if (data == nullptr && size != 0) {
        Report report{};
        report.imageSize = size;
        report.analysisComplete = false;
        Finding finding{};
        finding.code = FindingCode::NoJffs2Node;
        finding.severity = Severity::Error;
        finding.detail = "null input pointer";
        report.findings.push_back(std::move(finding));
        return report;
    }
    return Analyzer(data, size, config).run();
}

Report analyze(const std::vector<std::uint8_t>& image, const Config& config) {
    return analyze(image.data(), image.size(), config);
}

bool Report::hasErrors() const noexcept {
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error) {
            return true;
        }
    }
    return false;
}

bool Report::isSafe() const noexcept {
    return analysisComplete && !hasErrors();
}

std::string toString(FindingCode code) {
    switch (code) {
        case FindingCode::NoJffs2Node:
            return "NoJffs2Node";
        case FindingCode::UnexpectedData:
            return "UnexpectedData";
        case FindingCode::MixedEndianness:
            return "MixedEndianness";
        case FindingCode::NodeStartUnaligned:
            return "NodeStartUnaligned";
        case FindingCode::NodeTruncated:
            return "NodeTruncated";
        case FindingCode::NodeLengthTooSmall:
            return "NodeLengthTooSmall";
        case FindingCode::NodeLengthUnaligned:
            return "NodeLengthUnaligned";
        case FindingCode::NodeCrossesEraseBlock:
            return "NodeCrossesEraseBlock";
        case FindingCode::NodeOverlap:
            return "NodeOverlap";
        case FindingCode::UnknownNodeType:
            return "UnknownNodeType";
        case FindingCode::HeaderCrcMismatch:
            return "HeaderCrcMismatch";
        case FindingCode::InodeDataOutOfBounds:
            return "InodeDataOutOfBounds";
        case FindingCode::InodeDataCrcMismatch:
            return "InodeDataCrcMismatch";
        case FindingCode::DirentNodeCrcMismatch:
            return "DirentNodeCrcMismatch";
        case FindingCode::DirentNameCrcMismatch:
            return "DirentNameCrcMismatch";
        case FindingCode::DirentNameOutOfBounds:
            return "DirentNameOutOfBounds";
        case FindingCode::DirentNameTooLong:
            return "DirentNameTooLong";
        case FindingCode::DirentEmptyName:
            return "DirentEmptyName";
        case FindingCode::DirentIllegalPathCharacter:
            return "DirentIllegalPathCharacter";
        case FindingCode::DirentDotMismatch:
            return "DirentDotMismatch";
        case FindingCode::InodeOffsetOverflow:
            return "InodeOffsetOverflow";
        case FindingCode::InodeFragmentOutsideIsize:
            return "InodeFragmentOutsideIsize";
        case FindingCode::InodeCompressionRatio:
            return "InodeCompressionRatio";
        case FindingCode::InodeDsizeTooLarge:
            return "InodeDsizeTooLarge";
        case FindingCode::InodeHoleTooLarge:
            return "InodeHoleTooLarge";
        case FindingCode::InodeVersionSpan:
            return "InodeVersionSpan";
        case FindingCode::InodeTooManyFragments:
            return "InodeTooManyFragments";
        case FindingCode::InodeTotalDecompressedTooLarge:
            return "InodeTotalDecompressedTooLarge";
        case FindingCode::DirentCycle:
            return "DirentCycle";
        case FindingCode::TooManyNodes:
            return "TooManyNodes";
        case FindingCode::TooManyFindings:
            return "TooManyFindings";
    }
    return "UnknownFinding";
}

std::string toString(Severity severity) {
    switch (severity) {
        case Severity::Info:
            return "info";
        case Severity::Warning:
            return "warning";
        case Severity::Error:
            return "error";
    }
    return "unknown";
}

std::string toString(Endianness endianness) {
    switch (endianness) {
        case Endianness::Unknown:
            return "unknown";
        case Endianness::Little:
            return "little";
        case Endianness::Big:
            return "big";
    }
    return "unknown";
}

}
