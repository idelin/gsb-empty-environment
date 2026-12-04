#include "ubifs_audit/ubifs_audit.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace ubifs_audit {

namespace {

constexpr std::size_t kCommonHeaderSize = 24;
constexpr std::size_t kKeyLength = 8;
constexpr std::size_t kMaxKeyLength = 16;
constexpr std::size_t kIndexFixedSize = 28;
constexpr std::size_t kBranchFixedSize = 12;
constexpr std::size_t kBranchSize = kBranchFixedSize + kKeyLength;
constexpr std::size_t kSuperblockMinParse = 128;
constexpr std::size_t kMasterMinParse = 60;
constexpr std::size_t kDentFixedSize = 56;
constexpr std::size_t kDataFixedSize = 48;
constexpr std::uint16_t kMaxNameLength = 255;
constexpr std::uint32_t kBlockSize = 4096;
constexpr std::uint32_t kMaxLebSize = 1U << 24;

constexpr std::size_t kOffsetMagic = 0;
constexpr std::size_t kOffsetCrc = 4;
constexpr std::size_t kOffsetSequence = 8;
constexpr std::size_t kOffsetLength = 16;
constexpr std::size_t kOffsetNodeType = 20;
constexpr std::size_t kOffsetGroupType = 21;

constexpr std::size_t kSbKeyHash = 26;
constexpr std::size_t kSbKeyFormat = 27;
constexpr std::size_t kSbMinIoSize = 32;
constexpr std::size_t kSbLebSize = 36;
constexpr std::size_t kSbLebCount = 40;
constexpr std::size_t kSbMaxLebCount = 44;
constexpr std::size_t kSbFormatVersion = 80;
constexpr std::size_t kSbDefaultCompression = 84;

constexpr std::size_t kMstCommitNumber = 32;
constexpr std::size_t kMstRootLeb = 48;
constexpr std::size_t kMstRootOffset = 52;
constexpr std::size_t kMstRootLength = 56;

constexpr std::size_t kIdxChildCount = 24;
constexpr std::size_t kIdxLevel = 26;
constexpr std::size_t kIdxBranches = 28;

constexpr std::size_t kDentKey = 24;
constexpr std::size_t kDentInum = 40;
constexpr std::size_t kDentType = 49;
constexpr std::size_t kDentNameLength = 50;
constexpr std::size_t kDentName = 56;

constexpr std::size_t kDataSize = 40;

std::uint16_t readLe16(const std::uint8_t* pointer) {
    return static_cast<std::uint16_t>(pointer[0] |
                                      (static_cast<std::uint16_t>(pointer[1]) << 8));
}

std::uint32_t readLe32(const std::uint8_t* pointer) {
    return static_cast<std::uint32_t>(pointer[0]) |
           (static_cast<std::uint32_t>(pointer[1]) << 8) |
           (static_cast<std::uint32_t>(pointer[2]) << 16) |
           (static_cast<std::uint32_t>(pointer[3]) << 24);
}

std::uint64_t readLe64(const std::uint8_t* pointer) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(pointer[i]) << (8U * i);
    }
    return value;
}

int compareKeys(const std::array<std::uint8_t, kKeyLength>& left,
                 const std::array<std::uint8_t, kKeyLength>& right) {
    const std::uint32_t left_first = readLe32(left.data());
    const std::uint32_t right_first = readLe32(right.data());
    if (left_first != right_first) {
        return left_first < right_first ? -1 : 1;
    }
    const std::uint32_t left_second = readLe32(left.data() + 4);
    const std::uint32_t right_second = readLe32(right.data() + 4);
    if (left_second != right_second) {
        return left_second < right_second ? -1 : 1;
    }
    return 0;
}

std::string keyToHex(const std::array<std::uint8_t, kKeyLength>& key) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(key.size() * 2);
    for (std::uint8_t byte : key) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0x0F]);
    }
    return result;
}

std::string sanitizeForMessage(const std::string& value) {
    std::string result;
    result.reserve(value.size());
    for (char character : value) {
        const auto byte = static_cast<unsigned char>(character);
        if (character == '\n' || character == '\r' || character == '\t') {
            result.push_back('?');
        } else if (byte < 0x20U || byte == 0x7FU) {
            result += "\\x";
            static const char hex[] = "0123456789abcdef";
            result.push_back(hex[byte >> 4]);
            result.push_back(hex[byte & 0x0FU]);
        } else {
            result.push_back(character);
        }
    }
    return result;
}

std::string jsonEscape(const std::string& value) {
    std::string result;
    result.reserve(value.size() + 8);
    for (char character : value) {
        const auto byte = static_cast<unsigned char>(character);
        switch (character) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (byte < 0x20U) {
                    static const char hex[] = "0123456789abcdef";
                    result += "\\u00";
                    result.push_back(hex[byte >> 4]);
                    result.push_back(hex[byte & 0x0FU]);
                } else {
                    result.push_back(character);
                }
                break;
        }
    }
    return result;
}

struct DentRecord {
    NodeInfo node;
    std::uint64_t parent_inode = 0;
    std::uint64_t child_inode = 0;
    std::uint8_t target_type = 0;
    std::uint16_t name_length = 0;
    std::string name;
};

struct IndexEdge {
    Location target;
    std::array<std::uint8_t, kKeyLength> key{};
};

class Analyzer {
public:
    Analyzer(const std::uint8_t* image, std::size_t size, Options options)
        : image_(image), size_(size), options_(std::move(options)) {}

    Report run() {
        if (image_ == nullptr || size_ == 0) {
            emit(makeAlert(Severity::Critical, AlertCode::EmptyImage, Location{}, 0,
                           "UBIFS image buffer is empty"));
            return finish();
        }
        if (size_ < kCommonHeaderSize) {
            emit(makeAlert(Severity::Critical, AlertCode::ImageBufferTooSmall,
                           Location{0, 0}, size_,
                           "Image is smaller than a UBIFS common header",
                           "size=" + std::to_string(size_)));
            return finish();
        }

        initializeGeometry();
        scanMagicCandidates();
        auditSuperblock();
        auditMastersAndRoot();
        auditIndexNodes();
        auditMetadataNodes();
        detectIndexCycles();
        detectDirectoryCycles();
        detectIntervalOverlaps();
        return finish();
    }

private:
    const std::uint8_t* image_;
    std::size_t size_;
    Options options_;
    Report report_;
    std::uint32_t leb_size_ = 0;
    std::uint32_t leb_count_ = 0;
    std::map<Location, NodeInfo> nodes_;
    std::map<Location, std::vector<IndexEdge>> index_edges_;
    std::map<Location, std::array<std::uint8_t, kKeyLength>> target_keys_;
    std::set<Location> referenced_targets_;
    std::vector<DentRecord> dent_records_;

    Alert makeAlert(Severity severity, AlertCode code, Location location,
                    std::uint64_t end_offset, std::string message,
                    std::string detail = {},
                    Location related = Location{}) const {
        Alert alert;
        alert.severity = severity;
        alert.code = code;
        alert.code_name = alertCodeName(code);
        alert.message = std::move(message);
        alert.location = location;
        alert.end_offset = end_offset;
        alert.related_location = related;
        alert.detail = std::move(detail);
        return alert;
    }

    void emit(Alert alert) {
        if (options_.max_alerts == 0 || report_.alerts.size() < options_.max_alerts) {
            report_.alerts.push_back(std::move(alert));
        }
    }

    std::uint64_t absoluteOffset(const Location& location) const {
        return static_cast<std::uint64_t>(location.leb) * leb_size_ +
               location.offset;
    }

    NodeInfo* findNode(const Location& location) {
        auto iterator = nodes_.find(location);
        return iterator == nodes_.end() ? nullptr : &iterator->second;
    }

    void initializeGeometry() {
        std::uint32_t superblock_leb_size = 0;
        std::uint32_t superblock_leb_count = 0;
        if (size_ >= kSbLebCount + sizeof(std::uint32_t) &&
            readLe32(image_ + kOffsetMagic) == UBIFS_NODE_MAGIC) {
            superblock_leb_size = readLe32(image_ + kSbLebSize);
            superblock_leb_count = readLe32(image_ + kSbLebCount);
        }

        if (options_.leb_size != 0) {
            leb_size_ = options_.leb_size;
            if (superblock_leb_size != 0 && superblock_leb_size != leb_size_) {
                emit(makeAlert(
                    Severity::Medium, AlertCode::GeometryMismatch, Location{0, 0}, 0,
                    "Caller-provided LEB size differs from superblock geometry",
                    "options.leb_size=" + std::to_string(leb_size_) +
                        ", superblock.leb_size=" + std::to_string(superblock_leb_size)));
            }
        } else if (superblock_leb_size >= kCommonHeaderSize &&
                   superblock_leb_size <= kMaxLebSize) {
            leb_size_ = superblock_leb_size;
        } else {
            leb_size_ = size_ <= kMaxLebSize ? static_cast<std::uint32_t>(size_)
                                             : 4096;
            emit(makeAlert(Severity::High, AlertCode::GeometryInvalid,
                           Location{0, 0}, 0,
                           "Superblock LEB size is missing or invalid; using fallback geometry",
                           "leb_size=" + std::to_string(leb_size_)));
        }

        if (options_.leb_count != 0) {
            leb_count_ = options_.leb_count;
        } else if (superblock_leb_count != 0) {
            leb_count_ = superblock_leb_count;
        } else {
            const std::uint64_t inferred =
                (size_ + leb_size_ - 1U) / leb_size_;
            leb_count_ = inferred > UINT32_MAX ? UINT32_MAX
                                               : static_cast<std::uint32_t>(inferred);
        }

        if (leb_size_ < kCommonHeaderSize || leb_size_ > kMaxLebSize) {
            emit(makeAlert(Severity::Critical, AlertCode::GeometryInvalid,
                           Location{0, 0}, 0, "LEB size is outside the supported range",
                           "leb_size=" + std::to_string(leb_size_)));
            leb_size_ = 4096;
        }
        if (leb_count_ == 0) {
            leb_count_ = 1;
        }
    }

    void scanMagicCandidates() {
        const std::uint64_t leb_count_in_buffer =
            (size_ + leb_size_ - 1U) / leb_size_;
        for (std::uint64_t leb64 = 0; leb64 < leb_count_in_buffer; ++leb64) {
            if (leb64 > UINT32_MAX) {
                break;
            }
            const auto leb = static_cast<std::uint32_t>(leb64);
            const std::uint64_t leb_start = leb64 * leb_size_;
            if (leb_start >= size_) {
                break;
            }
            const std::uint64_t leb_bytes =
                std::min<std::uint64_t>(leb_size_, size_ - leb_start);
            const std::uint64_t step = options_.exhaustive_magic_scan ? 1 : 8;
            for (std::uint64_t offset = 0; offset + 4 <= leb_bytes;
                 offset += step) {
                const std::size_t absolute = static_cast<std::size_t>(leb_start + offset);
                if (readLe32(image_ + absolute) == UBIFS_NODE_MAGIC) {
                    considerCandidate(leb, offset);
                }
                if (step == 1) {
                    // The loop increment is in the for statement; this branch
                    // keeps the stepping explicit for the non-exhaustive mode.
                }
            }
        }
    }

    NodeInfo* considerCandidate(std::uint32_t leb, std::uint64_t offset) {
        const Location location{leb, offset};
        if (nodes_.find(location) != nodes_.end()) {
            return &nodes_.find(location)->second;
        }

        const std::uint64_t absolute64 = absoluteOffset(location);
        if (absolute64 + kCommonHeaderSize > size_) {
            emit(makeAlert(Severity::Critical, AlertCode::ImageBufferTooSmall,
                           location, size_,
                           "Common header is truncated at image end"));
            return nullptr;
        }
        const auto absolute = static_cast<std::size_t>(absolute64);

        const std::uint32_t actual_magic = readLe32(image_ + absolute + kOffsetMagic);
        if (actual_magic != UBIFS_NODE_MAGIC) {
            emit(makeAlert(Severity::Critical, AlertCode::CommonHeaderMagic, location,
                           offset + kCommonHeaderSize,
                           "UBIFS common header magic is invalid",
                           "expected=0x" + hex32(UBIFS_NODE_MAGIC) +
                               ", actual=0x" + hex32(actual_magic)));
            return nullptr;
        }

        NodeInfo node;
        node.location = location;
        node.magic_ok = true;
        node.stored_crc = readLe32(image_ + absolute + kOffsetCrc);
        node.sequence = readLe64(image_ + absolute + kOffsetSequence);
        node.length = readLe32(image_ + absolute + kOffsetLength);
        node.node_type = image_[absolute + kOffsetNodeType];
        node.group_type = image_[absolute + kOffsetGroupType];
        node.header_ok = node.length >= kCommonHeaderSize;

        if (!node.header_ok) {
            emit(makeAlert(Severity::Critical, AlertCode::NodeLengthTooSmall, location,
                           offset + node.length,
                           "Common header declares a node shorter than 24 bytes",
                           "ch_len=" + std::to_string(node.length)));
        }
        if (node.node_type > static_cast<std::uint8_t>(NodeType::Auth)) {
            emit(makeAlert(Severity::Medium, AlertCode::UnknownNodeType, location,
                           offset + node.length, "Unknown UBIFS node type",
                           "node_type=" + std::to_string(node.node_type)));
        }

        const std::uint64_t logical_end = offset + node.length;
        const std::uint64_t image_end = absolute64 + node.length;
        node.bounds_ok = node.header_ok && logical_end <= leb_size_ &&
                        image_end <= size_;

        if (node.header_ok && logical_end > leb_size_) {
            if (node.length > leb_size_) {
                emit(makeAlert(Severity::Critical, AlertCode::NodeLengthOverflow,
                               location, offset + node.length,
                               "Node length exceeds the LEB size",
                               "ch_len=" + std::to_string(node.length) +
                                   ", leb_size=" + std::to_string(leb_size_)));
            } else {
                emit(makeAlert(Severity::Critical, AlertCode::NodeCrossesLeb, location,
                               offset + node.length,
                               "Node interval crosses the LEB boundary",
                               "offset=" + std::to_string(offset) +
                                   ", ch_len=" + std::to_string(node.length)));
            }
        } else if (node.header_ok && image_end > size_) {
            emit(makeAlert(Severity::Critical, AlertCode::NodeBeyondImage, location,
                            image_end, "Node interval extends beyond the raw image buffer"));
        }

        if (options_.verify_crc && node.header_ok && node.bounds_ok) {
            node.calculated_crc = crc32Ubifs(
                image_ + absolute + 8, static_cast<std::size_t>(node.length - 8));
            node.crc_ok = node.calculated_crc == node.stored_crc;
            if (!node.crc_ok) {
                ++report_.crc_failures;
                AlertCode code = AlertCode::CommonHeaderChecksum;
                Severity severity = Severity::High;
                if (node.node_type == static_cast<std::uint8_t>(NodeType::Superblock)) {
                    code = AlertCode::SuperblockChecksum;
                    severity = Severity::Critical;
                } else if (node.node_type == static_cast<std::uint8_t>(NodeType::Master)) {
                    code = AlertCode::MasterChecksum;
                    severity = Severity::Critical;
                }
                emit(makeAlert(severity, code, location, offset + node.length,
                               "UBIFS common header CRC mismatch",
                               "stored=0x" + hex32(node.stored_crc) +
                                   ", calculated=0x" + hex32(node.calculated_crc)));
            }
        }

        auto inserted = nodes_.emplace(location, node);
        ++report_.scanned_nodes;
        return &inserted.first->second;
    }

    static std::string hex32(std::uint32_t value) {
        std::ostringstream stream;
        stream << std::hex << std::nouppercase << value;
        return stream.str();
    }

    void auditSuperblock() {
        const Location location{0, 0};
        report_.superblock_location = location;
        if (size_ < kCommonHeaderSize) {
            return;
        }
        if (readLe32(image_) != UBIFS_NODE_MAGIC) {
            emit(makeAlert(Severity::Critical, AlertCode::SuperblockMagic, location,
                           kCommonHeaderSize,
                           "Superblock common header magic is invalid",
                           "expected=0x" + hex32(UBIFS_NODE_MAGIC) +
                               ", actual=0x" + hex32(readLe32(image_))));
            return;
        }

        NodeInfo* superblock = considerCandidate(0, 0);
        const auto type = image_[kOffsetNodeType];
        if (type != static_cast<std::uint8_t>(NodeType::Superblock)) {
            emit(makeAlert(Severity::Critical, AlertCode::SuperblockFields, location, 0,
                           "LEB 0 node is not a UBIFS superblock",
                           "node_type=" + std::to_string(type) +
                               ", expected=" +
                               std::to_string(static_cast<int>(NodeType::Superblock))));
        }
        if (superblock != nullptr && superblock->length < kSuperblockMinParse) {
            emit(makeAlert(Severity::Critical, AlertCode::SuperblockTruncated, location,
                           superblock->length,
                           "Superblock is too short to contain geometry fields",
                           "ch_len=" + std::to_string(superblock->length)));
        }

        const bool fields_available = size_ >= kSuperblockMinParse &&
                                      (superblock == nullptr ||
                                       superblock->length >= kSuperblockMinParse);
        if (fields_available) {
            const std::uint8_t key_hash = image_[kSbKeyHash];
            const std::uint8_t key_format = image_[kSbKeyFormat];
            const std::uint32_t min_io = readLe32(image_ + kSbMinIoSize);
            const std::uint32_t sb_leb_size = readLe32(image_ + kSbLebSize);
            const std::uint32_t sb_leb_count = readLe32(image_ + kSbLebCount);
            const std::uint32_t max_leb_count = readLe32(image_ + kSbMaxLebCount);
            const std::uint32_t format_version = readLe32(image_ + kSbFormatVersion);
            const std::uint16_t compression = readLe16(image_ + kSbDefaultCompression);

            if (key_hash > 1) {
                emit(makeAlert(Severity::Medium, AlertCode::SuperblockFields, location, 0,
                               "Unsupported UBIFS key hash type",
                               "key_hash=" + std::to_string(key_hash)));
            }
            if (key_format != 0) {
                emit(makeAlert(Severity::Medium, AlertCode::SuperblockFields, location, 0,
                               "Unsupported UBIFS key format",
                               "key_format=" + std::to_string(key_format)));
            }
            if (min_io == 0 || min_io > leb_size_) {
                emit(makeAlert(Severity::High, AlertCode::SuperblockFields, location, 0,
                               "Superblock min_io_size is inconsistent with LEB geometry",
                               "min_io_size=" + std::to_string(min_io) +
                                   ", leb_size=" + std::to_string(leb_size_)));
            }
            if (sb_leb_size == 0 || sb_leb_size > kMaxLebSize) {
                emit(makeAlert(Severity::Critical, AlertCode::SuperblockFields, location, 0,
                               "Superblock LEB size is invalid",
                               "leb_size=" + std::to_string(sb_leb_size)));
            }
            if (sb_leb_count == 0) {
                emit(makeAlert(Severity::Critical, AlertCode::SuperblockFields, location, 0,
                               "Superblock LEB count is zero"));
            }
            if (max_leb_count != 0 && max_leb_count < sb_leb_count) {
                emit(makeAlert(Severity::Medium, AlertCode::SuperblockFields, location, 0,
                               "max_leb_cnt is smaller than leb_cnt",
                               "max_leb_cnt=" + std::to_string(max_leb_count) +
                                   ", leb_cnt=" + std::to_string(sb_leb_count)));
            }
            if (format_version > 8) {
                emit(makeAlert(Severity::Low, AlertCode::SuperblockFields, location, 0,
                               "Unknown/newer UBIFS format version",
                               "fmt_version=" + std::to_string(format_version)));
            }
            if (compression > 4) {
                emit(makeAlert(Severity::Low, AlertCode::SuperblockFields, location, 0,
                               "Unknown default compression type",
                               "default_compr=" + std::to_string(compression)));
            }
        }

        const std::uint64_t declared_image_size =
            static_cast<std::uint64_t>(leb_count_) * leb_size_;
        if (declared_image_size > size_) {
            emit(makeAlert(Severity::High, AlertCode::ImageTruncated, location, size_,
                           "Raw LEB buffer is shorter than the geometry declared by the image",
                           "declared_bytes=" + std::to_string(declared_image_size) +
                               ", buffer_bytes=" + std::to_string(size_)));
        }

        report_.superblock_valid =
            superblock != nullptr && superblock->magic_ok &&
            superblock->bounds_ok && superblock->crc_ok &&
            type == static_cast<std::uint8_t>(NodeType::Superblock) &&
            superblock->length >= kSuperblockMinParse;
    }

    bool checkPointerRange(std::uint32_t leb, std::uint64_t offset,
                           std::uint32_t length, AlertCode code, Severity severity,
                           const Location& related,
                           const std::string& context) {
        bool valid = true;
        if (leb >= leb_count_) {
            emit(makeAlert(severity, code, Location{leb, offset}, offset + length,
                           context + " points to a LEB outside leb_cnt",
                           "leb=" + std::to_string(leb) +
                               ", leb_count=" + std::to_string(leb_count_),
                           related));
            valid = false;
        }
        if (offset >= leb_size_) {
            emit(makeAlert(severity, code, Location{leb, offset}, offset + length,
                           context + " offset is outside its LEB",
                           "offset=" + std::to_string(offset) +
                               ", leb_size=" + std::to_string(leb_size_),
                           related));
            valid = false;
        }
        if (length < kCommonHeaderSize) {
            emit(makeAlert(severity, code, Location{leb, offset}, offset + length,
                           context + " target length is smaller than a common header",
                           "len=" + std::to_string(length), related));
            valid = false;
        }
        if (offset + length > leb_size_) {
            emit(makeAlert(severity, code, Location{leb, offset}, offset + length,
                           context + " target interval crosses its LEB boundary",
                           "offset=" + std::to_string(offset) +
                               ", len=" + std::to_string(length) +
                               ", leb_size=" + std::to_string(leb_size_),
                           related));
            valid = false;
        }
        const std::uint64_t absolute_end =
            static_cast<std::uint64_t>(leb) * leb_size_ + offset + length;
        if (absolute_end > size_) {
            emit(makeAlert(severity, code, Location{leb, offset}, absolute_end,
                           context + " target interval exceeds the raw image buffer",
                           "end=" + std::to_string(absolute_end) +
                               ", image_size=" + std::to_string(size_),
                           related));
            valid = false;
        }
        return valid;
    }

    void auditMastersAndRoot() {
        std::vector<NodeInfo*> masters;
        for (auto& entry : nodes_) {
            if (entry.second.node_type == static_cast<std::uint8_t>(NodeType::Master)) {
                masters.push_back(&entry.second);
            }
        }
        if (masters.empty()) {
            emit(makeAlert(Severity::Critical, AlertCode::MasterMissing,
                           Location{1, 0}, 0,
                           "No UBIFS master node was found in the raw LEB image"));
            return;
        }

        for (const NodeInfo* master : masters) {
            if (master->location.leb != 1 && master->location.leb != 2) {
                emit(makeAlert(Severity::High, AlertCode::MasterLocation,
                               master->location, master->location.offset + master->length,
                               "Master node is outside the fixed master area (LEB 1/2)"));
            }
            if (master->length < kMasterMinParse) {
                emit(makeAlert(Severity::High, AlertCode::MasterTruncated,
                               master->location, master->location.offset + master->length,
                               "Master node is too short to contain index root location"));
            }
        }

        NodeInfo* selected = nullptr;
        std::uint64_t selected_commit = 0;
        for (NodeInfo* master : masters) {
            if (!master->crc_ok || !master->bounds_ok ||
                master->length < kMasterMinParse) {
                continue;
            }
            const auto absolute = static_cast<std::size_t>(absoluteOffset(master->location));
            const std::uint64_t commit = readLe64(image_ + absolute + kMstCommitNumber);
            if (selected == nullptr || commit > selected_commit ||
                (commit == selected_commit && master->sequence > selected->sequence)) {
                selected = master;
                selected_commit = commit;
            }
        }

        if (selected == nullptr) {
            emit(makeAlert(Severity::Critical, AlertCode::MasterMissing, Location{1, 0}, 0,
                           "No CRC-valid master node can be used to locate the index root"));
            return;
        }

        report_.master_location = selected->location;
        report_.commit_number = selected_commit;
        report_.master_valid = true;

        const auto absolute = static_cast<std::size_t>(absoluteOffset(selected->location));
        const std::uint32_t root_leb = readLe32(image_ + absolute + kMstRootLeb);
        const std::uint32_t root_offset = readLe32(image_ + absolute + kMstRootOffset);
        const std::uint32_t root_length = readLe32(image_ + absolute + kMstRootLength);

        const Location root_location{root_leb, root_offset};
        report_.index_root_location = root_location;
        report_.index_root_length = root_length;

        const bool range_valid = checkPointerRange(
            root_leb, root_offset, root_length, AlertCode::IndexRootOutOfRange,
            Severity::Critical, selected->location, "Master index root");
        if (!range_valid) {
            return;
        }

        NodeInfo* root = considerCandidate(root_leb, root_offset);
        if (root == nullptr) {
            emit(makeAlert(Severity::Critical, AlertCode::IndexRootHeader, root_location,
                           root_offset + root_length,
                           "Index root common header is truncated"));
            return;
        }
        if (root->node_type != static_cast<std::uint8_t>(NodeType::Index)) {
            emit(makeAlert(Severity::Critical, AlertCode::IndexRootHeader, root_location,
                           root->location.offset + root->length,
                           "Master index root does not point to an indexing node",
                           "node_type=" + std::to_string(root->node_type) +
                               ", expected=" +
                               std::to_string(static_cast<int>(NodeType::Index)),
                           selected->location));
        }
        if (root_length != root->length) {
            emit(makeAlert(Severity::Medium, AlertCode::IndexRootHeader, root_location,
                           root->location.offset + root->length,
                           "Master root_len does not match the indexing node ch_len",
                           "master.root_len=" + std::to_string(root_length) +
                               ", ch_len=" + std::to_string(root->length),
                           selected->location));
        }
        report_.index_root_valid = root->bounds_ok && root->crc_ok &&
                                   root->node_type ==
                                       static_cast<std::uint8_t>(NodeType::Index) &&
                                   root_length == root->length;
    }

    void auditIndexNodes() {
        std::vector<Location> index_locations;
        for (auto& entry : nodes_) {
            if (entry.second.node_type == static_cast<std::uint8_t>(NodeType::Index)) {
                ++report_.index_node_count;
                index_locations.push_back(entry.first);
            }
        }
        for (const Location& location : index_locations) {
            if (NodeInfo* node = findNode(location)) {
                auditIndexNode(*node);
            }
        }
    }

    void auditIndexNode(const NodeInfo& node) {
        const Location& location = node.location;
        const auto absolute = static_cast<std::size_t>(absoluteOffset(location));
        if (node.length < kIndexFixedSize) {
            emit(makeAlert(Severity::Critical, AlertCode::IndexNodeTruncated, location,
                           location.offset + node.length,
                           "Indexing node header is shorter than 28 bytes"));
            return;
        }

        const std::uint16_t child_count = readLe16(image_ + absolute + kIdxChildCount);
        const std::uint16_t level = readLe16(image_ + absolute + kIdxLevel);
        if (child_count == 0) {
            emit(makeAlert(Severity::Medium, AlertCode::IndexChildCountInvalid, location,
                           location.offset + node.length,
                           "Indexing node has zero branches"));
        }

        const std::size_t payload_size = node.length - kIndexFixedSize;
        const std::size_t fit_count = payload_size / kBranchSize;
        const std::size_t parse_count =
            std::min<std::size_t>(child_count, fit_count);
        if (child_count > fit_count) {
            emit(makeAlert(Severity::High, AlertCode::IndexBranchTruncated, location,
                           location.offset + node.length,
                           "Indexing node declares more branches than its length contains",
                           "child_cnt=" + std::to_string(child_count) +
                               ", complete_branches=" + std::to_string(fit_count)));
        }

        std::array<std::uint8_t, kKeyLength> previous_key{};
        bool have_previous_key = false;
        std::vector<IndexEdge> edges;

        for (std::size_t i = 0; i < parse_count; ++i) {
            const std::size_t branch_offset = kIdxBranches + i * kBranchSize;
            const std::uint32_t target_leb =
                readLe32(image_ + absolute + branch_offset);
            // The branch layout is lnum@0, offs@4, len@8, key@12.
            const std::uint32_t target_offset =
                readLe32(image_ + absolute + branch_offset + 4);
            const std::uint32_t target_length =
                readLe32(image_ + absolute + branch_offset + 8);
            std::array<std::uint8_t, kKeyLength> key{};
            std::memcpy(key.data(), image_ + absolute + branch_offset + 12, kKeyLength);

            BranchInfo branch_info;
            branch_info.index_location = location;
            branch_info.branch_index = static_cast<std::uint32_t>(i);
            branch_info.target = Location{target_leb, target_offset};
            branch_info.target_length = target_length;
            branch_info.key = key;
            branch_info.child_count = child_count;
            branch_info.level = level;
            report_.branches.push_back(branch_info);

            target_keys_[branch_info.target] = key;
            referenced_targets_.insert(branch_info.target);

            if (have_previous_key && compareKeys(previous_key, key) >= 0) {
                std::string detail = "branch=" + std::to_string(i) +
                                     ", previous_key=" + keyToHex(previous_key) +
                                     ", key=" + keyToHex(key);
                emit(makeAlert(Severity::High, AlertCode::IndexKeyOrder, location,
                               location.offset + node.length,
                               "Index branch keys are not strictly increasing",
                               detail));
            }
            previous_key = key;
            have_previous_key = true;

            const Location target_location{target_leb, target_offset};
            const bool range_valid = checkPointerRange(
                target_leb, target_offset, target_length,
                AlertCode::IndexPointerOutOfRange, Severity::Critical,
                location, "Index branch");
            if (!range_valid) {
                continue;
            }

            NodeInfo* target = considerCandidate(target_leb, target_offset);
            if (target == nullptr) {
                emit(makeAlert(Severity::High, AlertCode::IndexPointerTarget,
                               target_location, target_offset + target_length,
                               "Index branch target header is unavailable"));
                continue;
            }
            if (target->node_type == static_cast<std::uint8_t>(NodeType::Index)) {
                edges.push_back(IndexEdge{target_location, key});
            }

            const bool bottom_points_to_index =
                level == 0 &&
                target->node_type == static_cast<std::uint8_t>(NodeType::Index);
            const bool upper_points_to_leaf =
                level > 0 &&
                target->node_type != static_cast<std::uint8_t>(NodeType::Index);
            if (bottom_points_to_index || upper_points_to_leaf) {
                emit(makeAlert(Severity::Medium, AlertCode::IndexLevelMismatch,
                               target_location,
                               target->location.offset + target->length,
                               "Index node level is inconsistent with branch target type",
                               "level=" + std::to_string(level) +
                                   ", target_type=" + std::to_string(target->node_type),
                               location));
            }
        }

        index_edges_[location] = std::move(edges);
    }

    void auditMetadataNodes() {
        for (const auto& entry : nodes_) {
            const NodeInfo& node = entry.second;
            if (!node.bounds_ok) {
                continue;
            }
            switch (static_cast<NodeType>(node.node_type)) {
                case NodeType::Inode:
                    auditInodeNode(node);
                    break;
                case NodeType::Dent:
                case NodeType::Xent:
                    auditDentNode(node);
                    break;
                case NodeType::Data:
                    auditDataNode(node);
                    break;
                default:
                    break;
            }
        }
    }

    void auditInodeNode(const NodeInfo& node) {
        if (node.length < kDentKey + kMaxKeyLength) {
            return;
        }
        const auto absolute = static_cast<std::size_t>(absoluteOffset(node.location));
        const std::uint32_t key_first = readLe32(image_ + absolute + kDentKey);
        const auto key_type = static_cast<KeyType>(key_first & 0x7U);
        const std::uint64_t inode_number = key_first >> 3;
        if (key_type != KeyType::Inode || inode_number == 0) {
            emit(makeAlert(Severity::Medium, AlertCode::InodeKeyInvalid, node.location,
                           node.location.offset + node.length,
                           "Inode node key does not encode a valid inode number",
                           "key_first=0x" + hex32(key_first)));
        }
    }

    void auditDataNode(const NodeInfo& node) {
        if (node.length < kDataFixedSize) {
            return;
        }
        const auto absolute = static_cast<std::size_t>(absoluteOffset(node.location));
        const std::uint32_t uncompressed_size =
            readLe32(image_ + absolute + kDataSize);
        if (uncompressed_size > kBlockSize) {
            emit(makeAlert(Severity::Medium, AlertCode::DataSizeInvalid, node.location,
                           node.location.offset + node.length,
                           "Data node declares an uncompressed block larger than UBIFS block size",
                           "size=" + std::to_string(uncompressed_size)));
        }
    }

    void auditDentNode(const NodeInfo& node) {
        if (node.length < kDentFixedSize) {
            return;
        }
        const auto absolute = static_cast<std::size_t>(absoluteOffset(node.location));
        const std::uint64_t child_inode = readLe64(image_ + absolute + kDentInum);
        const std::uint8_t target_type = image_[absolute + kDentType];
        const std::uint16_t declared_name_length =
            readLe16(image_ + absolute + kDentNameLength);

        std::uint32_t available_name_length =
            node.length >= kDentName ? node.length - kDentName : 0;
        std::uint16_t effective_name_length =
            static_cast<std::uint16_t>(
                std::min<std::uint32_t>(declared_name_length, available_name_length));

        if (declared_name_length > kMaxNameLength ||
            static_cast<std::uint64_t>(kDentName) + declared_name_length > node.length) {
            emit(makeAlert(Severity::Critical, AlertCode::DentNameLength, node.location,
                           node.location.offset + node.length,
                           "Directory entry name length exceeds the node payload",
                           "nlen=" + std::to_string(declared_name_length) +
                               ", ch_len=" + std::to_string(node.length)));
        }
        if (declared_name_length == 0) {
            emit(makeAlert(Severity::High, AlertCode::DentNameEmpty, node.location,
                           node.location.offset + node.length,
                           "Directory entry has an empty name"));
        }

        std::string name(reinterpret_cast<const char*>(image_ + absolute + kDentName),
                         effective_name_length);
        for (std::size_t i = 0; i < name.size(); ++i) {
            const auto byte = static_cast<unsigned char>(name[i]);
            if (byte == 0) {
                emit(makeAlert(Severity::Critical, AlertCode::DentNameNul, node.location,
                               node.location.offset + node.length,
                               "Directory entry name contains an embedded NUL",
                               "name=" + sanitizeForMessage(name)));
            } else if (byte == '/') {
                emit(makeAlert(Severity::Critical, AlertCode::DentNameSeparator,
                               node.location, node.location.offset + node.length,
                               "Directory entry name contains an illegal '/' path separator",
                               "name=" + sanitizeForMessage(name)));
            } else if (byte == '\\') {
                emit(makeAlert(Severity::High, AlertCode::DentNameSeparator, node.location,
                               node.location.offset + node.length,
                               "Directory entry name contains an illegal '\\' path separator",
                               "name=" + sanitizeForMessage(name)));
            }
        }
        if (name == "." || name == "..") {
            emit(makeAlert(Severity::High, AlertCode::DentNameReserved, node.location,
                           node.location.offset + node.length,
                           "Directory entry uses a reserved traversal name",
                           "name=" + name));
        }

        const std::uint32_t key_first = readLe32(image_ + absolute + kDentKey);
        const auto key_type = static_cast<KeyType>(key_first & 0x7U);
        std::uint64_t parent_inode = key_first >> 3;
        bool embedded_key_valid = key_type == KeyType::Dent && parent_inode != 0;

        auto branch_key = target_keys_.find(node.location);
        if (!embedded_key_valid && branch_key != target_keys_.end()) {
            const std::uint32_t branch_first = readLe32(branch_key->second.data());
            if ((branch_first & 0x7U) == static_cast<std::uint32_t>(KeyType::Dent)) {
                parent_inode = branch_first >> 3;
                embedded_key_valid = true;
            }
        }
        std::array<std::uint8_t, kKeyLength> embedded_key{};
        std::memcpy(embedded_key.data(), image_ + absolute + kDentKey, kKeyLength);
        if (embedded_key_valid && branch_key != target_keys_.end() &&
            std::memcmp(embedded_key.data(), branch_key->second.data(),
                        kKeyLength) != 0) {
            emit(makeAlert(Severity::Medium, AlertCode::DentKeyMismatch, node.location,
                           node.location.offset + node.length,
                           "Embedded dent key differs from the indexing branch key",
                           "embedded=" + keyToHex(embedded_key) +
                               ", branch=" + keyToHex(branch_key->second)));
        }

        DentRecord record;
        record.node = node;
        record.parent_inode = parent_inode;
        record.child_inode = child_inode;
        record.target_type = target_type;
        record.name_length = declared_name_length;
        record.name = std::move(name);
        dent_records_.push_back(std::move(record));
    }

    void detectIndexCycles() {
        if (!report_.index_root_valid) {
            return;
        }
        const Location root = report_.index_root_location;
        if (findNode(root) == nullptr ||
            findNode(root)->node_type != static_cast<std::uint8_t>(NodeType::Index)) {
            return;
        }

        std::set<Location> active;
        std::set<Location> completed;
        std::vector<Location> path;
        std::size_t visited = 0;

        std::function<void(const Location&, std::uint32_t)> visit =
            [&](const Location& location, std::uint32_t depth) {
                if (depth > options_.max_index_depth) {
                    emit(makeAlert(Severity::Critical, AlertCode::IndexTraversalLimit,
                                   location, 0,
                                   "Index tree traversal exceeded the configured depth limit"));
                    return;
                }
                auto active_iterator = active.find(location);
                if (active_iterator != active.end()) {
                    auto cycle_start = std::find(path.begin(), path.end(), location);
                    std::string cycle;
                    for (auto it = cycle_start; it != path.end(); ++it) {
                        cycle += locationToString(*it) + " -> ";
                    }
                    cycle += locationToString(location);
                    emit(makeAlert(Severity::Critical, AlertCode::IndexAncestorCycle,
                                   location, 0,
                                   "Indexing-node pointer forms an ancestor cycle",
                                   cycle));
                    return;
                }
                if (completed.count(location) != 0) {
                    return;
                }
                if (++visited > options_.max_index_nodes) {
                    emit(makeAlert(Severity::Critical, AlertCode::IndexTraversalLimit,
                                   location, 0,
                                   "Index tree traversal exceeded the configured node limit"));
                    return;
                }

                active.insert(location);
                path.push_back(location);
                auto edges = index_edges_.find(location);
                if (edges != index_edges_.end()) {
                    for (const IndexEdge& edge : edges->second) {
                        referenced_targets_.insert(edge.target);
                        visit(edge.target, depth + 1);
                    }
                }
                path.pop_back();
                active.erase(location);
                completed.insert(location);
            };

        visit(root, 0);
    }

    static std::string locationToString(const Location& location) {
        return "LEB " + std::to_string(location.leb) + ":" +
               std::to_string(location.offset);
    }

    void detectDirectoryCycles() {
        std::map<std::uint64_t, std::vector<const DentRecord*>> adjacency;
        for (const DentRecord& dent : dent_records_) {
            if (dent.target_type == 1 && dent.parent_inode != 0 &&
                dent.child_inode != 0) {
                adjacency[dent.parent_inode].push_back(&dent);
            }
        }

        std::map<std::uint64_t, int> state;
        std::vector<std::uint64_t> path;
        std::function<bool(std::uint64_t)> visit = [&](std::uint64_t inode) -> bool {
            state[inode] = 1;
            path.push_back(inode);
            auto edges = adjacency.find(inode);
            if (edges != adjacency.end()) {
                for (const DentRecord* dent : edges->second) {
                    const std::uint64_t child = dent->child_inode;
                    if (state[child] == 0) {
                        if (visit(child)) {
                            return true;
                        }
                    } else if (state[child] == 1) {
                        auto cycle_start = std::find(path.begin(), path.end(), child);
                        std::string cycle;
                        for (auto it = cycle_start; it != path.end(); ++it) {
                            cycle += std::to_string(*it) + " -> ";
                        }
                        cycle += std::to_string(child);
                        emit(makeAlert(
                            Severity::Critical, AlertCode::DentParentCycle,
                            dent->node.location,
                            dent->node.location.offset + dent->node.length,
                            "Directory parent/child inode graph contains a cycle",
                            "cycle=" + cycle + ", name=" + sanitizeForMessage(dent->name)));
                        return true;
                    }
                }
            }
            path.pop_back();
            state[inode] = 2;
            return false;
        };

        for (const auto& entry : adjacency) {
            if (state[entry.first] == 0 && visit(entry.first)) {
                break;
            }
        }
    }

    void detectIntervalOverlaps() {
        std::map<std::uint32_t, std::vector<const NodeInfo*>> by_leb;
        for (const auto& entry : nodes_) {
            const NodeInfo& node = entry.second;
            if (node.bounds_ok && node.crc_ok) {
                by_leb[node.location.leb].push_back(&node);
            }
        }

        for (auto& entry : by_leb) {
            const std::vector<const NodeInfo*>& nodes = entry.second;
            std::uint64_t max_end = 0;
            const NodeInfo* owner = nullptr;
            for (const NodeInfo* node : nodes) {
                const std::uint64_t end = node->location.offset + node->length;
                if (owner != nullptr && node->location.offset < max_end) {
                    emit(makeAlert(
                        Severity::Critical, AlertCode::NodeIntervalOverlap,
                        node->location, end,
                        "Valid UBIFS node intervals overlap within one LEB",
                        "current=" + locationToString(node->location) + " len=" +
                            std::to_string(node->length) +
                            ", previous_owner=" + locationToString(owner->location) +
                            " len=" + std::to_string(owner->length)));
                }
                if (end > max_end) {
                    max_end = end;
                    owner = node;
                }
            }
        }
    }

    Report finish() {
        report_.leb_size = leb_size_;
        report_.leb_count = leb_count_;
        report_.dent_node_count = dent_records_.size();
        if (options_.collect_nodes) {
            report_.nodes.reserve(nodes_.size());
            for (const auto& entry : nodes_) {
                report_.nodes.push_back(entry.second);
            }
        }
        report_.sortAlerts();
        return std::move(report_);
    }
};

}  // namespace

std::uint32_t crc32Ubifs(const std::uint8_t* data, std::size_t size,
                        std::uint32_t initial) {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t index = 0; index < 256; ++index) {
            std::uint32_t crc = index;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1U) != 0 ? (0xEDB88320U ^ (crc >> 1))
                                      : (crc >> 1);
            }
            values[index] = crc;
        }
        return values;
    }();

    std::uint32_t crc = initial;
    for (std::size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc;
}

Report analyzeImage(const std::uint8_t* image, std::size_t size,
                    const Options& options) {
    Analyzer analyzer(image, size, options);
    return analyzer.run();
}

Report analyzeImage(const std::vector<std::uint8_t>& image,
                    const Options& options) {
    return analyzeImage(image.data(), image.size(), options);
}

const char* severityName(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Low: return "LOW";
        case Severity::Medium: return "MEDIUM";
        case Severity::High: return "HIGH";
        case Severity::Critical: return "CRITICAL";
    }
    return "UNKNOWN";
}

const char* severityJsonName(Severity severity) {
    switch (severity) {
        case Severity::Info: return "info";
        case Severity::Low: return "low";
        case Severity::Medium: return "medium";
        case Severity::High: return "high";
        case Severity::Critical: return "critical";
    }
    return "unknown";
}

const char* nodeTypeName(std::uint8_t node_type) {
    switch (static_cast<NodeType>(node_type)) {
        case NodeType::Inode: return "inode";
        case NodeType::Data: return "data";
        case NodeType::Dent: return "dent";
        case NodeType::Xent: return "xent";
        case NodeType::Trun: return "trun";
        case NodeType::Pad: return "pad";
        case NodeType::Superblock: return "superblock";
        case NodeType::Master: return "master";
        case NodeType::Reference: return "reference";
        case NodeType::Index: return "index";
        case NodeType::CommitStart: return "commit_start";
        case NodeType::Orphan: return "orphan";
        case NodeType::Auth: return "auth";
    }
    return "unknown";
}

const char* alertCodeName(AlertCode code) {
    switch (code) {
        case AlertCode::EmptyImage: return "UBIFS_EMPTY_IMAGE";
        case AlertCode::ImageBufferTooSmall: return "UBIFS_IMAGE_BUFFER_TOO_SMALL";
        case AlertCode::GeometryInvalid: return "UBIFS_GEOMETRY_INVALID";
        case AlertCode::GeometryMismatch: return "UBIFS_GEOMETRY_MISMATCH";
        case AlertCode::ImageTruncated: return "UBIFS_IMAGE_TRUNCATED";
        case AlertCode::SuperblockMissing: return "UBIFS_SUPERBLOCK_MISSING";
        case AlertCode::SuperblockMagic: return "UBIFS_SUPERBLOCK_MAGIC";
        case AlertCode::SuperblockChecksum: return "UBIFS_SUPERBLOCK_CHECKSUM";
        case AlertCode::SuperblockTruncated: return "UBIFS_SUPERBLOCK_TRUNCATED";
        case AlertCode::SuperblockFields: return "UBIFS_SUPERBLOCK_FIELDS";
        case AlertCode::MasterMissing: return "UBIFS_MASTER_MISSING";
        case AlertCode::MasterMagic: return "UBIFS_MASTER_MAGIC";
        case AlertCode::MasterChecksum: return "UBIFS_MASTER_CHECKSUM";
        case AlertCode::MasterTruncated: return "UBIFS_MASTER_TRUNCATED";
        case AlertCode::MasterLocation: return "UBIFS_MASTER_LOCATION";
        case AlertCode::MasterFields: return "UBIFS_MASTER_FIELDS";
        case AlertCode::IndexRootOutOfRange: return "UBIFS_INDEX_ROOT_OUT_OF_RANGE";
        case AlertCode::IndexRootHeader: return "UBIFS_INDEX_ROOT_HEADER";
        case AlertCode::IndexRootChecksum: return "UBIFS_INDEX_ROOT_CHECKSUM";
        case AlertCode::CommonHeaderMagic: return "UBIFS_COMMON_HEADER_MAGIC";
        case AlertCode::CommonHeaderChecksum: return "UBIFS_COMMON_HEADER_CHECKSUM";
        case AlertCode::NodeLengthTooSmall: return "UBIFS_NODE_LENGTH_TOO_SMALL";
        case AlertCode::NodeLengthOverflow: return "UBIFS_NODE_LENGTH_OVERFLOW";
        case AlertCode::NodeCrossesLeb: return "UBIFS_NODE_CROSSES_LEB";
        case AlertCode::NodeBeyondImage: return "UBIFS_NODE_BEYOND_IMAGE";
        case AlertCode::UnknownNodeType: return "UBIFS_UNKNOWN_NODE_TYPE";
        case AlertCode::IndexNodeTruncated: return "UBIFS_INDEX_NODE_TRUNCATED";
        case AlertCode::IndexBranchTruncated: return "UBIFS_INDEX_BRANCH_TRUNCATED";
        case AlertCode::IndexChildCountInvalid: return "UBIFS_INDEX_CHILD_COUNT_INVALID";
        case AlertCode::IndexKeyOrder: return "UBIFS_INDEX_KEY_ORDER";
        case AlertCode::IndexPointerOutOfRange: return "UBIFS_INDEX_POINTER_OUT_OF_RANGE";
        case AlertCode::IndexPointerTarget: return "UBIFS_INDEX_POINTER_TARGET";
        case AlertCode::IndexLevelMismatch: return "UBIFS_INDEX_LEVEL_MISMATCH";
        case AlertCode::IndexAncestorCycle: return "UBIFS_INDEX_ANCESTOR_CYCLE";
        case AlertCode::IndexTraversalLimit: return "UBIFS_INDEX_TRAVERSAL_LIMIT";
        case AlertCode::NodeIntervalOverlap: return "UBIFS_NODE_INTERVAL_OVERLAP";
        case AlertCode::InodeKeyInvalid: return "UBIFS_INODE_KEY_INVALID";
        case AlertCode::DataSizeInvalid: return "UBIFS_DATA_SIZE_INVALID";
        case AlertCode::DentNameLength: return "UBIFS_DENT_NAME_LENGTH";
        case AlertCode::DentNameEmpty: return "UBIFS_DENT_NAME_EMPTY";
        case AlertCode::DentNameSeparator: return "UBIFS_DENT_NAME_SEPARATOR";
        case AlertCode::DentNameNul: return "UBIFS_DENT_NAME_NUL";
        case AlertCode::DentNameReserved: return "UBIFS_DENT_NAME_RESERVED";
        case AlertCode::DentParentCycle: return "UBIFS_DENT_PARENT_CYCLE";
        case AlertCode::DentKeyMismatch: return "UBIFS_DENT_KEY_MISMATCH";
    }
    return "UBIFS_UNKNOWN_ALERT";
}

bool Report::clean() const {
    return alerts.empty();
}

std::size_t Report::alertCount(Severity severity) const {
    return static_cast<std::size_t>(
        std::count_if(alerts.begin(), alerts.end(),
                      [severity](const Alert& alert) { return alert.severity == severity; }));
}

void Report::sortAlerts() {
    std::sort(alerts.begin(), alerts.end(), [](const Alert& left, const Alert& right) {
        if (left.severity != right.severity) {
            return static_cast<int>(left.severity) > static_cast<int>(right.severity);
        }
        if (left.code != right.code) {
            return static_cast<std::uint32_t>(left.code) <
                   static_cast<std::uint32_t>(right.code);
        }
        if (left.location.leb != right.location.leb) {
            return left.location.leb < right.location.leb;
        }
        return left.location.offset < right.location.offset;
    });
}

std::string Report::toText() const {
    std::ostringstream output;
    output << "UBIFS static audit report\n";
    output << "LEB size: " << leb_size << ", LEB count: " << leb_count
           << ", nodes: " << nodes.size() << ", alerts: " << alerts.size() << "\n";
    for (const Alert& alert : alerts) {
        output << '[' << severityName(alert.severity) << "] " << alert.code_name
               << " LEB " << alert.location.leb << ":0x" << std::hex
               << alert.location.offset << std::dec;
        if (alert.end_offset != 0) {
            output << "-0x" << std::hex << alert.end_offset << std::dec;
        }
        output << " " << alert.message;
        if (!alert.detail.empty()) {
            output << " (" << alert.detail << ')';
        }
        output << '\n';
    }
    return output.str();
}

std::string Report::toJson() const {
    std::ostringstream output;
    output << '{'
           << "\"leb_size\":" << leb_size << ','
           << "\"leb_count\":" << leb_count << ','
           << "\"scanned_nodes\":" << scanned_nodes << ','
           << "\"index_nodes\":" << index_node_count << ','
           << "\"dent_nodes\":" << dent_node_count << ','
           << "\"clean\":" << (clean() ? "true" : "false") << ','
           << "\"severity_counts\":{"
           << "\"critical\":" << alertCount(Severity::Critical) << ','
           << "\"high\":" << alertCount(Severity::High) << ','
           << "\"medium\":" << alertCount(Severity::Medium) << ','
           << "\"low\":" << alertCount(Severity::Low) << ','
           << "\"info\":" << alertCount(Severity::Info) << "},"
           << "\"alerts\":[";
    for (std::size_t i = 0; i < alerts.size(); ++i) {
        const Alert& alert = alerts[i];
        if (i != 0) {
            output << ',';
        }
        output << '{'
               << "\"severity\":\"" << severityJsonName(alert.severity) << "\","
               << "\"code\":\"" << alert.code_name << "\","
               << "\"message\":\"" << jsonEscape(alert.message) << "\","
               << "\"leb\":" << alert.location.leb << ','
               << "\"offset\":" << alert.location.offset << ','
               << "\"end_offset\":" << alert.end_offset << ','
               << "\"related_leb\":" << alert.related_location.leb << ','
               << "\"related_offset\":" << alert.related_location.offset << ','
               << "\"detail\":\"" << jsonEscape(alert.detail) << "\"}";
    }
    output << "]}";
    return output.str();
}

}  // namespace ubifs_audit
