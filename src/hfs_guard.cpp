#include "hfs_guard/hfs_guard.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace hfs_guard {
namespace {

constexpr std::uint64_t kVolumeHeaderPrimaryOffset = 1024;
constexpr std::uint32_t kVolumeHeaderSize = 512;
constexpr std::uint16_t kVolumeHeaderSignature = 0x482B;     // 'H+'
constexpr std::uint16_t kVolumeHeaderSignatureHfsX = 0x4858; // 'HX'
constexpr std::uint16_t kVolumeHeaderVersionHfsPlus = 4;
constexpr std::uint16_t kVolumeHeaderVersionHfsX = 5;

constexpr std::uint32_t kCatalogFolderRecord = 1;
constexpr std::uint32_t kCatalogFileRecord = 2;
constexpr std::uint32_t kCatalogFolderThreadRecord = 3;
constexpr std::uint32_t kCatalogFileThreadRecord = 4;

constexpr std::uint16_t kCatalogHasLinkChain = 0x0020;
constexpr std::uint32_t kHardLinkFileType = 0x686C6E6B; // 'hlnk'
constexpr std::uint32_t kHfsPlusCreator = 0x6866732B;    // 'hfs+'

constexpr std::uint8_t kBtLeafNode = 0xFF; // signed -1 on disk
constexpr std::uint8_t kBtIndexNode = 0x00;
constexpr std::uint8_t kBtHeaderNode = 0x01;
constexpr std::uint8_t kBtMapNode = 0x02;
constexpr std::uint8_t kForkTypeData = 0x00;
constexpr std::uint8_t kForkTypeResource = 0xFF;

std::uint16_t read_u16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

std::uint32_t read_u32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t read_u64(const std::uint8_t* data) {
    return (static_cast<std::uint64_t>(read_u32(data)) << 32U) |
           static_cast<std::uint64_t>(read_u32(data + 4));
}

std::uint64_t saturating_add(std::uint64_t left, std::uint64_t right) {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return left + right;
}

std::string decimal_value(std::uint64_t value) {
    std::ostringstream stream;
    stream << value;
    return stream.str();
}

struct Extent {
    std::uint32_t start = 0;
    std::uint32_t count = 0;
    std::uint64_t descriptor_offset = 0;
};

struct ForkRecord {
    std::uint64_t logical_size = 0;
    std::uint32_t clump_size = 0;
    std::uint32_t total_blocks = 0;
    std::vector<Extent> extents;
    std::uint64_t source_offset = 0;
};

struct VolumeHeader {
    bool parsed = false;
    std::uint64_t offset = 0;
    std::uint16_t signature = 0;
    std::uint16_t version = 0;
    std::uint32_t block_size = 0;
    std::uint32_t total_blocks = 0;
    std::uint32_t free_blocks = 0;
    ForkRecord allocation_fork;
    ForkRecord extents_fork;
    ForkRecord catalog_fork;
    ForkRecord attributes_fork;
    ForkRecord startup_fork;
};

struct ExtentOverflowRecord {
    std::uint32_t file_id = 0;
    std::uint8_t fork_type = 0;
    std::uint32_t key_start_block = 0;
    std::vector<Extent> extents;
    std::uint64_t record_offset = 0;
    std::uint32_t node = 0;
    std::uint16_t record_index = 0;
};

struct BTreeHeader {
    std::uint16_t tree_depth = 0;
    std::uint32_t root_node = 0;
    std::uint32_t leaf_records = 0;
    std::uint32_t first_leaf_node = 0;
    std::uint32_t last_leaf_node = 0;
    std::uint16_t node_size = 0;
    std::uint16_t max_key_length = 0;
    std::uint32_t total_nodes = 0;
    std::uint32_t free_nodes = 0;
    std::uint16_t btree_type = 0;
    std::uint8_t key_compare_type = 0;
    std::uint32_t attributes = 0;
    std::uint64_t record_offset = 0;
    bool valid = false;
};

struct RecordSpan {
    std::uint16_t start = 0;
    std::uint16_t end = 0;
    bool valid = false;
};

struct NodeInfo {
    bool read = false;
    bool blank = false;
    std::uint32_t number = 0;
    std::uint64_t node_offset = 0;
    std::uint32_t f_link = 0;
    std::uint32_t b_link = 0;
    std::uint8_t kind = 0;
    std::uint8_t height = 0;
    std::uint16_t num_records = 0;
    std::vector<RecordSpan> records;
};

struct CatalogObject {
    bool is_folder = false;
    bool indirect_inode = false;
    std::uint32_t id = 0;
    std::uint32_t parent_id = 0;
    std::uint16_t flags = 0;
    std::uint32_t bsd_special = 0;
    std::uint32_t fd_type = 0;
    std::uint32_t fd_creator = 0;
    std::uint64_t record_offset = 0;
    std::uint32_t node = 0;
    std::uint16_t record_index = 0;
};

struct CatalogThread {
    bool is_folder = false;
    std::uint32_t object_id = 0;
    std::uint32_t parent_id = 0;
    std::uint32_t name_length = 0;
    std::uint64_t record_offset = 0;
    std::uint32_t node = 0;
    std::uint16_t record_index = 0;
};

struct CnidEdge {
    std::uint32_t from = 0;
    std::uint32_t to = 0;
    std::uint64_t offset = 0;
    std::uint32_t node = 0;
    std::uint16_t record = 0;
    bool link_edge = false;
};

struct ExtentUse {
    std::uint32_t owner_id = 0;
    std::uint8_t fork_type = 0;
    std::uint32_t start = 0;
    std::uint32_t count = 0;
    std::uint64_t descriptor_offset = 0;
    std::uint32_t node = kNoNode;
    std::uint16_t record = kNoRecord;
};

struct ForkGroup {
    ForkRecord fork;
    std::uint32_t owner_id = 0;
    std::uint8_t fork_type = 0;
    TreeKind source_tree = TreeKind::none;
    std::uint32_t source_node = kNoNode;
    std::uint16_t source_record = kNoRecord;
    bool overflow_applied = false;
};

struct OverflowGroup {
    std::uint32_t file_id = 0;
    std::uint8_t fork_type = 0;
    std::vector<ExtentOverflowRecord> records;
};

class ForkReader {
public:
    ForkReader(const std::uint8_t* image, std::uint64_t image_size,
               const std::vector<Extent>& extents, std::uint32_t block_size)
        : image_(image),
          image_size_(image_size),
          extents_(extents),
          block_size_(block_size) {}

    bool read(std::uint64_t logical_offset, std::uint64_t size,
              std::vector<std::uint8_t>& output,
              std::uint64_t* physical_start = nullptr) const {
        output.clear();
        if (size == 0) {
            return true;
        }
        if (block_size_ == 0 || logical_offset > capacity()) {
            return false;
        }

        const std::uint64_t requested_end =
            logical_offset > std::numeric_limits<std::uint64_t>::max() - size
                ? std::numeric_limits<std::uint64_t>::max()
                : logical_offset + size;
        if (requested_end > capacity()) {
            return false;
        }

        output.reserve(static_cast<std::size_t>(
            std::min<std::uint64_t>(size, 1024U * 1024U)));
        std::uint64_t extent_logical = 0;
        std::uint64_t remaining = size;
        bool first_chunk = true;
        for (const Extent& extent : extents_) {
            const std::uint64_t extent_bytes =
                static_cast<std::uint64_t>(extent.count) * block_size_;
            if (extent_bytes >
                std::numeric_limits<std::uint64_t>::max() - extent_logical) {
                output.clear();
                return false;
            }
            const std::uint64_t extent_end = extent_logical + extent_bytes;
            if (requested_end <= extent_logical) {
                break;
            }
            if (logical_offset < extent_end) {
                const std::uint64_t within =
                    logical_offset > extent_logical
                        ? logical_offset - extent_logical
                        : 0;
                const std::uint64_t physical =
                    static_cast<std::uint64_t>(extent.start) * block_size_ +
                    within;
                const std::uint64_t take =
                    std::min(remaining, extent_bytes - within);
                if (physical > image_size_ ||
                    take > image_size_ - physical) {
                    output.clear();
                    return false;
                }
                if (first_chunk && physical_start != nullptr) {
                    *physical_start = physical;
                    first_chunk = false;
                }
                const std::uint8_t* source =
                    image_ + static_cast<std::size_t>(physical);
                output.insert(output.end(), source,
                              source + static_cast<std::size_t>(take));
                remaining -= take;
                if (remaining == 0) {
                    return true;
                }
                logical_offset += take;
            }
            extent_logical = extent_end;
        }
        output.clear();
        return false;
    }

    std::uint64_t capacity() const {
        std::uint64_t total = 0;
        for (const Extent& extent : extents_) {
            const std::uint64_t bytes =
                static_cast<std::uint64_t>(extent.count) * block_size_;
            if (bytes > std::numeric_limits<std::uint64_t>::max() - total) {
                return std::numeric_limits<std::uint64_t>::max();
            }
            total += bytes;
        }
        return total;
    }

private:
    const std::uint8_t* image_ = nullptr;
    std::uint64_t image_size_ = 0;
    const std::vector<Extent>& extents_;
    std::uint32_t block_size_ = 0;
};

class ScannerImpl {
public:
    ScannerImpl(const std::uint8_t* image, std::uint64_t image_size,
                const ScanOptions& options)
        : image_(image), image_size_(image_size), options_(options) {}

    ScanResult run() {
        result_.image_size = image_size_;
        if (image_ == nullptr || image_size_ == 0) {
            add(ViolationCode::io_error, TreeKind::none, 0,
                "image data is empty");
            return result_;
        }
        if (image_size_ < kVolumeHeaderPrimaryOffset + kVolumeHeaderSize) {
            add(ViolationCode::image_truncated, TreeKind::volume_header, 0,
                "image is too small to contain a primary HFS+ volume header");
            return result_;
        }

        VolumeHeader primary;
        if (!parse_volume_header(kVolumeHeaderPrimaryOffset, primary)) {
            add(ViolationCode::volume_header_out_of_range,
                TreeKind::volume_header, kVolumeHeaderPrimaryOffset,
                "primary volume header is not readable");
            return result_;
        }
        primary_ = primary;
        result_.block_size = primary.block_size;
        result_.total_blocks = primary.total_blocks;
        validate_volume_header(primary, "primary", true);
        register_volume_forks(primary);

        VolumeHeader alternate;
        const std::uint64_t alternate_offset = locate_alternate_header(primary);
        bool alternate_readable = false;
        if (alternate_offset >= kVolumeHeaderSize &&
            alternate_offset <= image_size_ - kVolumeHeaderSize) {
            alternate_readable =
                parse_volume_header(alternate_offset, alternate);
        }
        if (!alternate_readable) {
            if (options_.require_alternate_volume_header) {
                add(ViolationCode::volume_header_out_of_range,
                    TreeKind::volume_header, alternate_offset,
                    "alternate volume header is missing or outside the image");
            }
        } else {
            validate_volume_header(alternate, "alternate", false);
            compare_volume_headers(primary, alternate);
        }

        if (!valid_geometry(primary)) {
            return result_;
        }

        scan_extents_tree();
        apply_known_overflow_extents();
        scan_catalog_tree();
        apply_known_overflow_extents();
        validate_fork_block_counts();
        if (options_.check_extent_aliases) {
            check_extent_aliases();
        }
        if (options_.check_cnid_cycles) {
            check_cnid_cycles();
        }
        return result_;
    }

private:
    void add(ViolationCode code, TreeKind tree, std::uint64_t offset,
             const std::string& detail, std::uint32_t node = kNoNode,
             std::uint16_t record = kNoRecord,
             Severity severity = Severity::error) {
        if (result_.violations.size() >= options_.max_findings) {
            return;
        }
        const std::uint64_t key =
            (static_cast<std::uint64_t>(static_cast<std::uint16_t>(code))
             << 56U) |
            (offset & 0x00FFFFFFFFFFFFFFULL);
        const std::uint64_t compound =
            key ^ (static_cast<std::uint64_t>(node) << 20U) ^
            static_cast<std::uint64_t>(record);
        if (reported_.count(compound) != 0) {
            return;
        }
        reported_.insert(compound);
        Violation violation;
        violation.code = code;
        violation.severity = severity;
        violation.tree = tree;
        violation.offset = offset;
        violation.node = node;
        violation.record = record;
        violation.detail = detail;
        result_.violations.push_back(std::move(violation));
    }

    static bool is_power_of_two(std::uint32_t value) {
        return value != 0 && (value & (value - 1U)) == 0;
    }

    bool parse_volume_header(std::uint64_t offset, VolumeHeader& header) const {
        if (offset > image_size_ ||
            image_size_ - offset < kVolumeHeaderSize) {
            return false;
        }
        const std::uint8_t* raw = image_ + offset;
        header.parsed = true;
        header.offset = offset;
        header.signature = read_u16(raw + 0);
        header.version = read_u16(raw + 2);
        header.block_size = read_u32(raw + 40);
        header.total_blocks = read_u32(raw + 44);
        header.free_blocks = read_u32(raw + 48);
        header.allocation_fork =
            parse_fork_record(raw + 112, offset + 112);
        header.extents_fork = parse_fork_record(raw + 192, offset + 192);
        header.catalog_fork = parse_fork_record(raw + 272, offset + 272);
        header.attributes_fork = parse_fork_record(raw + 352, offset + 352);
        header.startup_fork = parse_fork_record(raw + 432, offset + 432);
        return true;
    }

    ForkRecord parse_fork_record(const std::uint8_t* raw,
                                 std::uint64_t source_offset) const {
        ForkRecord fork;
        fork.logical_size = read_u64(raw + 0);
        fork.clump_size = read_u32(raw + 8);
        fork.total_blocks = read_u32(raw + 12);
        fork.source_offset = source_offset;
        for (std::uint32_t i = 0; i < 8; ++i) {
            Extent extent;
            extent.start = read_u32(raw + 16 + i * 8);
            extent.count = read_u32(raw + 20 + i * 8);
            extent.descriptor_offset = source_offset + 16 + i * 8;
            fork.extents.push_back(extent);
        }
        return fork;
    }

    bool valid_geometry(const VolumeHeader& header) const {
        if (!header.parsed || header.block_size == 0 ||
            header.total_blocks == 0) {
            return false;
        }
        if (!is_power_of_two(header.block_size) ||
            header.block_size < 512) {
            return false;
        }
        return true;
    }

    void validate_volume_header(const VolumeHeader& header,
                                const char* label, bool primary) {
        const std::uint64_t base = header.offset;
        if (header.signature != kVolumeHeaderSignature &&
            header.signature != kVolumeHeaderSignatureHfsX) {
            add(ViolationCode::volume_signature_invalid,
                TreeKind::volume_header, base,
                std::string(label) +
                    " volume signature is neither H+ nor HX");
        } else {
            const std::uint16_t expected =
                header.signature == kVolumeHeaderSignatureHfsX
                    ? kVolumeHeaderVersionHfsX
                    : kVolumeHeaderVersionHfsPlus;
            if (header.version != expected) {
                add(ViolationCode::volume_version_invalid,
                    TreeKind::volume_header, base + 2,
                    std::string(label) + " signature/version pair is invalid");
            }
        }

        if (!is_power_of_two(header.block_size) ||
            header.block_size < 512) {
            add(ViolationCode::volume_geometry_invalid,
                TreeKind::volume_header, base + 40,
                std::string(label) +
                    " block size is not a power of two >= 512");
        }
        if (header.total_blocks == 0) {
            add(ViolationCode::volume_geometry_invalid,
                TreeKind::volume_header, base + 44,
                std::string(label) + " total block count is zero");
        }
        if (header.block_size != 0 && header.total_blocks != 0) {
            const std::uint64_t volume_bytes =
                static_cast<std::uint64_t>(header.block_size) *
                header.total_blocks;
            if (volume_bytes > image_size_) {
                add(ViolationCode::image_truncated,
                    TreeKind::volume_header, base + 44,
                    std::string(label) + " block geometry describes " +
                        decimal_value(volume_bytes) +
                        " bytes, beyond the image size " +
                        decimal_value(image_size_));
            }
            if (volume_bytes < kVolumeHeaderPrimaryOffset +
                                  kVolumeHeaderSize) {
                add(ViolationCode::volume_geometry_invalid,
                    TreeKind::volume_header, base + 40,
                    std::string(label) +
                        " block geometry is smaller than the volume header");
            }
        }

        validate_fork(header.allocation_fork, 6, kForkTypeData,
                      TreeKind::volume_header, kNoNode, kNoRecord,
                      primary);
        validate_fork(header.extents_fork, 3, kForkTypeData,
                      TreeKind::volume_header, kNoNode, kNoRecord,
                      primary);
        validate_fork(header.catalog_fork, 4, kForkTypeData,
                      TreeKind::volume_header, kNoNode, kNoRecord,
                      primary);
        validate_fork(header.attributes_fork, 8, kForkTypeData,
                      TreeKind::volume_header, kNoNode, kNoRecord,
                      primary);
        validate_fork(header.startup_fork, 7, kForkTypeData,
                      TreeKind::volume_header, kNoNode, kNoRecord,
                      primary);
    }

    void validate_fork(const ForkRecord& fork, std::uint32_t owner_id,
                       std::uint8_t fork_type, TreeKind tree,
                       std::uint32_t node, std::uint16_t record,
                       bool collect) {
        std::uint64_t block_sum = 0;
        std::uint64_t logical_capacity = 0;
        bool saw_empty = false;
        for (std::size_t i = 0; i < fork.extents.size(); ++i) {
            const Extent& extent = fork.extents[i];
            const bool empty = extent.count == 0;
            if (empty) {
                if (extent.start != 0) {
                    add(ViolationCode::fork_extent_invalid, tree,
                        extent.descriptor_offset,
                        "extent " + decimal_value(i) +
                            " has a non-zero start block with block count 0",
                        node, record);
                }
                saw_empty = true;
                continue;
            }
            if (saw_empty) {
                add(ViolationCode::fork_extent_invalid, tree,
                    extent.descriptor_offset,
                    "used extent follows an unused extent slot", node,
                    record);
            }
            block_sum = saturating_add(block_sum, extent.count);
            logical_capacity = saturating_add(
                logical_capacity,
                static_cast<std::uint64_t>(extent.count) *
                    static_cast<std::uint64_t>(
                        std::max(primary_block_size(), 1U)));
            const std::uint64_t end =
                static_cast<std::uint64_t>(extent.start) + extent.count;
            if (end > 0xFFFFFFFFULL) {
                add(ViolationCode::fork_extent_wrap, tree,
                    extent.descriptor_offset,
                    "extent " + decimal_value(i) + " wraps 32-bit address space: "
                        "startBlock=" +
                        decimal_value(extent.start) + ", blockCount=" +
                        decimal_value(extent.count), node, record);
                continue;
            }
            if (primary_total_blocks() != 0 &&
                (extent.start >= primary_total_blocks() ||
                 end > primary_total_blocks())) {
                add(ViolationCode::fork_extent_out_of_range, tree,
                    extent.descriptor_offset,
                    "extent " + decimal_value(i) +
                        " exceeds the volume: startBlock=" +
                        decimal_value(extent.start) + ", endBlock=" +
                        decimal_value(end) + ", totalBlocks=" +
                        decimal_value(primary_total_blocks()), node, record);
                continue;
            }
            if (collect) {
                ExtentUse use;
                use.owner_id = owner_id;
                use.fork_type = fork_type;
                use.start = extent.start;
                use.count = extent.count;
                use.descriptor_offset = extent.descriptor_offset;
                use.node = node;
                use.record = record;
                extent_uses_.push_back(use);
            }
        }
        if (collect) {
            const std::uint64_t key =
                (static_cast<std::uint64_t>(owner_id) << 8U) |
                static_cast<std::uint64_t>(fork_type);
            auto found = fork_groups_.find(key);
            if (found == fork_groups_.end()) {
                ForkGroup group;
                group.fork = fork;
                group.owner_id = owner_id;
                group.fork_type = fork_type;
                group.source_tree = tree;
                group.source_node = node;
                group.source_record = record;
                fork_groups_.emplace(key, std::move(group));
            } else {
                for (const Extent& extent : fork.extents) {
                    found->second.fork.extents.push_back(extent);
                }
                if (found->second.fork.total_blocks < fork.total_blocks) {
                    found->second.fork.total_blocks = fork.total_blocks;
                }
                if (found->second.fork.logical_size < fork.logical_size) {
                    found->second.fork.logical_size = fork.logical_size;
                }
            }
        }
        if (fork.total_blocks != 0 && block_sum > fork.total_blocks) {
            add(ViolationCode::fork_block_count_mismatch, tree,
                fork.source_offset,
                "fork declares " + decimal_value(fork.total_blocks) +
                    " blocks but inline extents contain at least " +
                    decimal_value(block_sum), node, record);
        }
        if (block_sum != 0 && fork.total_blocks != 0 &&
            block_sum >= fork.total_blocks &&
            fork.logical_size > logical_capacity) {
            add(ViolationCode::fork_extent_invalid, tree, fork.source_offset,
                "fork logical size exceeds the byte capacity of its extents",
                node, record, Severity::warning);
        }
    }

    std::uint32_t primary_block_size() const {
        return primary_.block_size;
    }

    std::uint32_t primary_total_blocks() const {
        return primary_.total_blocks;
    }

    void register_volume_forks(VolumeHeader& header) {
        primary_ = header;
        register_group_const(header.extents_fork, 3, kForkTypeData);
        register_group_const(header.catalog_fork, 4, kForkTypeData);
        register_group_const(header.allocation_fork, 6, kForkTypeData);
        register_group_const(header.startup_fork, 7, kForkTypeData);
        register_group_const(header.attributes_fork, 8, kForkTypeData);
    }

    void register_group_const(const ForkRecord& fork, std::uint32_t owner_id,
                              std::uint8_t fork_type) {
        const std::uint64_t key =
            (static_cast<std::uint64_t>(owner_id) << 8U) |
            static_cast<std::uint64_t>(fork_type);
        if (fork_groups_.count(key) != 0) {
            return;
        }
        ForkGroup group;
        group.fork = fork;
        group.owner_id = owner_id;
        group.fork_type = fork_type;
        group.source_tree = TreeKind::volume_header;
        fork_groups_.emplace(key, std::move(group));
    }

    std::uint64_t locate_alternate_header(
        const VolumeHeader& header) const {
        if (header.block_size != 0 && header.total_blocks != 0) {
            const std::uint64_t volume_bytes =
                static_cast<std::uint64_t>(header.block_size) *
                header.total_blocks;
            if (volume_bytes >= 1024 + kVolumeHeaderSize &&
                volume_bytes <= image_size_) {
                return volume_bytes - 1024;
            }
        }
        if (image_size_ >= 1024 + kVolumeHeaderSize) {
            return image_size_ - 1024;
        }
        return 0;
    }

    static bool same_extent_sets(const ForkRecord& left,
                                 const ForkRecord& right) {
        if (left.logical_size != right.logical_size ||
            left.total_blocks != right.total_blocks) {
            return false;
        }
        for (std::size_t i = 0; i < left.extents.size(); ++i) {
            if (left.extents[i].start != right.extents[i].start ||
                left.extents[i].count != right.extents[i].count) {
                return false;
            }
        }
        return true;
    }

    void compare_volume_headers(const VolumeHeader& primary,
                                const VolumeHeader& alternate) {
        if (primary.signature != alternate.signature) {
            add(ViolationCode::volume_header_mismatch,
                TreeKind::volume_header, alternate.offset,
                "primary and alternate volume signatures differ");
        }
        if (primary.version != alternate.version) {
            add(ViolationCode::volume_header_mismatch,
                TreeKind::volume_header, alternate.offset + 2,
                "primary and alternate volume versions differ");
        }
        if (primary.block_size != alternate.block_size) {
            add(ViolationCode::volume_header_mismatch,
                TreeKind::volume_header, alternate.offset + 40,
                "primary and alternate block sizes differ");
        }
        if (primary.total_blocks != alternate.total_blocks) {
            add(ViolationCode::volume_header_mismatch,
                TreeKind::volume_header, alternate.offset + 44,
                "primary and alternate total block counts differ");
        }
        const ForkRecord* primary_forks[] = {
            &primary.allocation_fork, &primary.extents_fork,
            &primary.catalog_fork, &primary.attributes_fork,
            &primary.startup_fork};
        const ForkRecord* alternate_forks[] = {
            &alternate.allocation_fork, &alternate.extents_fork,
            &alternate.catalog_fork, &alternate.attributes_fork,
            &alternate.startup_fork};
        const char* names[] = {"allocation", "extents", "catalog",
                               "attributes", "startup"};
        for (std::size_t i = 0; i < 5; ++i) {
            if (!same_extent_sets(*primary_forks[i], *alternate_forks[i])) {
                add(ViolationCode::volume_header_mismatch,
                    TreeKind::volume_header,
                    alternate.offset + 112 + i * 80,
                    std::string("primary and alternate ") + names[i] +
                        " fork descriptors differ");
            }
        }
    }

    std::uint64_t key_for_owner(std::uint32_t owner_id,
                                std::uint8_t fork_type) const {
        return (static_cast<std::uint64_t>(owner_id) << 8U) |
               static_cast<std::uint64_t>(fork_type);
    }

    const ForkGroup* group_for(std::uint32_t owner_id,
                               std::uint8_t fork_type) {
        auto found = fork_groups_.find(key_for_owner(owner_id, fork_type));
        if (found == fork_groups_.end()) {
            return nullptr;
        }
        return &found->second;
    }

    ForkGroup* mutable_group_for(std::uint32_t owner_id,
                                 std::uint8_t fork_type) {
        auto found = fork_groups_.find(key_for_owner(owner_id, fork_type));
        if (found == fork_groups_.end()) {
            return nullptr;
        }
        return &found->second;
    }

    struct TreeScan {
        BTreeHeader header;
        std::vector<NodeInfo> nodes;
        const ForkGroup* group = nullptr;
        bool usable = false;
    };

    void scan_extents_tree() {
        const ForkGroup* group = group_for(3, kForkTypeData);
        if (group == nullptr) {
            add(ViolationCode::btree_header_invalid,
                TreeKind::extents_overflow, 0,
                "extents overflow fork is absent from the volume header");
            return;
        }
        TreeScan scan;
        if (!scan_btree(*group, TreeKind::extents_overflow, scan)) {
            return;
        }
        parse_extents_records(scan);
    }

    void scan_catalog_tree() {
        const ForkGroup* group = group_for(4, kForkTypeData);
        if (group == nullptr) {
            add(ViolationCode::btree_header_invalid, TreeKind::catalog, 0,
                "catalog fork is absent from the volume header");
            return;
        }
        TreeScan scan;
        if (!scan_btree(*group, TreeKind::catalog, scan)) {
            return;
        }
        parse_catalog_records(scan);
        validate_catalog_threads();
    }

    bool scan_btree(const ForkGroup& group, TreeKind tree, TreeScan& scan) {
        if (group.fork.extents.empty()) {
            add(ViolationCode::btree_header_invalid, tree,
                group.fork.source_offset,
                "B-tree fork has no allocation extents");
            return false;
        }

        ForkReader reader(image_, image_size_, group.fork.extents,
                          primary_block_size());
        std::vector<std::uint8_t> first;
        std::uint64_t node_zero_offset = 0;
        if (!reader.read(0, 512, first, &node_zero_offset) ||
            first.size() < 512) {
            add(ViolationCode::btree_header_invalid, tree,
                group.fork.source_offset,
                "B-tree node 0 cannot be read from the fork extents");
            return false;
        }
        const std::uint32_t zero_f_link = read_u32(first.data() + 0);
        const std::uint32_t zero_b_link = read_u32(first.data() + 4);
        const std::uint8_t zero_kind = first[8];
        const std::uint8_t zero_height = first[9];
        const std::uint16_t zero_records = read_u16(first.data() + 10);
        if (zero_kind != kBtHeaderNode || zero_height != 0 ||
            zero_f_link != 0 || zero_b_link != 0) {
            add(ViolationCode::btree_header_invalid, tree, node_zero_offset,
                "B-tree node 0 descriptor is not a header descriptor");
        }
        if (zero_records == 0) {
            add(ViolationCode::btree_header_invalid, tree, node_zero_offset + 10,
                "B-tree header node contains no header record");
        }

        BTreeHeader header;
        header.record_offset = node_zero_offset + 14;
        header.tree_depth = read_u16(first.data() + 14 + 0);
        header.root_node = read_u32(first.data() + 14 + 2);
        header.leaf_records = read_u32(first.data() + 14 + 6);
        header.first_leaf_node = read_u32(first.data() + 14 + 10);
        header.last_leaf_node = read_u32(first.data() + 14 + 14);
        header.node_size = read_u16(first.data() + 14 + 18);
        header.max_key_length = read_u16(first.data() + 14 + 20);
        header.total_nodes = read_u32(first.data() + 14 + 22);
        header.free_nodes = read_u32(first.data() + 14 + 26);
        header.btree_type = read_u16(first.data() + 14 + 30);
        header.key_compare_type = first[14 + 37];
        header.attributes = read_u32(first.data() + 14 + 38);

        bool header_ok = true;
        if (header.node_size < 512 ||
            !is_power_of_two(header.node_size) ||
            header.node_size > 32768) {
            add(ViolationCode::btree_header_invalid, tree,
                header.record_offset + 18,
                "B-tree node size is not a power of two in [512, 32768]");
            header_ok = false;
        }
        if (header.tree_depth == 0 || header.tree_depth > 64) {
            add(ViolationCode::btree_height_invalid, tree,
                header.record_offset,
                "B-tree depth is zero or unreasonable");
            header_ok = false;
        }
        if (header.total_nodes == 0) {
            add(ViolationCode::btree_header_invalid, tree,
                header.record_offset + 22,
                "B-tree total node count is zero");
            header_ok = false;
        }
        if (header.total_nodes > 0 &&
            header.root_node >= header.total_nodes) {
            add(ViolationCode::btree_header_invalid, tree,
                header.record_offset + 2,
                "B-tree root node index is outside totalNodes");
            header_ok = false;
        }
        if (header.free_nodes > header.total_nodes) {
            add(ViolationCode::btree_header_invalid, tree,
                header.record_offset + 26,
                "B-tree freeNodes exceeds totalNodes");
        }
        if (header.leaf_records != 0 &&
            (header.first_leaf_node >= header.total_nodes ||
             header.last_leaf_node >= header.total_nodes)) {
            add(ViolationCode::btree_header_invalid, tree,
                header.record_offset + 10,
                "B-tree first/last leaf node index is outside totalNodes");
            header_ok = false;
        }
        if (header.node_size >= 512 && group.fork.logical_size != 0) {
            const std::uint64_t capacity =
                group.fork.logical_size / header.node_size;
            if (header.total_nodes > capacity) {
                add(ViolationCode::btree_header_invalid, tree,
                    header.record_offset + 22,
                    "B-tree totalNodes exceeds the fork's node capacity");
                header_ok = false;
            }
        }
        if (!header_ok) {
            scan.header = header;
            return false;
        }
        header.valid = true;

        std::uint32_t nodes_to_scan = header.total_nodes;
        if (nodes_to_scan > options_.max_btree_nodes) {
            add(ViolationCode::resource_limit, tree, header.record_offset + 22,
                "B-tree node count exceeds the configured scan limit");
            nodes_to_scan =
                static_cast<std::uint32_t>(options_.max_btree_nodes);
            if (header.root_node >= nodes_to_scan ||
                (header.leaf_records != 0 &&
                 header.last_leaf_node >= nodes_to_scan)) {
                scan.header = header;
                return false;
            }
        }

        scan.header = header;
        scan.group = &group;
        scan.nodes.resize(nodes_to_scan);
        for (std::uint32_t number = 0; number < nodes_to_scan; ++number) {
            NodeInfo& node = scan.nodes[number];
            node.number = number;
            std::vector<std::uint8_t> bytes;
            std::uint64_t physical = 0;
            if (!reader.read(static_cast<std::uint64_t>(number) *
                                 header.node_size,
                             header.node_size, bytes, &physical) ||
                bytes.size() != header.node_size) {
                add(ViolationCode::btree_node_out_of_range, tree,
                    group.fork.source_offset,
                    "B-tree node " + decimal_value(number) +
                        " cannot be mapped from the fork extents",
                    number);
                continue;
            }
            node.read = true;
            node.node_offset = physical;
            parse_node_descriptor(bytes, node, tree);
        }
        if (scan.nodes.empty() || !scan.nodes[0].read) {
            return false;
        }

        validate_node_links(scan, tree);
        validate_node_heights(scan, tree);
        validate_index_traversal(scan, tree);
        validate_leaf_chain(scan, tree);
        scan.usable = true;
        return true;
    }

    void parse_node_descriptor(const std::vector<std::uint8_t>& bytes,
                               NodeInfo& node, TreeKind tree) {
        node.f_link = read_u32(bytes.data() + 0);
        node.b_link = read_u32(bytes.data() + 4);
        node.kind = bytes[8];
        node.height = bytes[9];
        node.num_records = read_u16(bytes.data() + 10);
        const bool descriptor_zero =
            node.f_link == 0 && node.b_link == 0 && node.kind == 0 &&
            node.height == 0 && node.num_records == 0;
        bool all_zero = true;
        for (std::uint8_t value : bytes) {
            if (value != 0) {
                all_zero = false;
                break;
            }
        }
        node.blank = descriptor_zero && all_zero;
        if (node.blank) {
            return;
        }
        parse_record_offsets(bytes, node, tree);
    }

    void parse_record_offsets(const std::vector<std::uint8_t>& bytes,
                              NodeInfo& node, TreeKind tree) {
        const std::uint32_t node_size =
            static_cast<std::uint32_t>(bytes.size());
        if (node.num_records > 0 &&
            static_cast<std::uint32_t>(node.num_records) + 1U >
                (node_size - 14U) / 2U) {
            add(ViolationCode::btree_record_count_invalid, tree,
                node.node_offset + 10,
                "record count cannot fit an offset table in the node",
                node.number, kNoRecord);
            return;
        }
        const std::uint32_t table_start =
            node_size -
            static_cast<std::uint32_t>(node.num_records + 1U) * 2U;
        std::vector<std::uint16_t> offsets;
        offsets.reserve(static_cast<std::size_t>(node.num_records) + 1U);
        for (std::uint16_t i = 0; i < node.num_records; ++i) {
            const std::uint32_t entry =
                node_size - static_cast<std::uint32_t>(i + 1U) * 2U;
            const std::uint16_t value = read_u16(bytes.data() + entry);
            offsets.push_back(value);
            if (value < 14 || value > table_start) {
                add(ViolationCode::btree_record_offset_invalid, tree,
                    node.node_offset + entry,
                    "record " + decimal_value(i) +
                        " offset is outside the record area",
                    node.number, i);
            }
        }
        const std::uint16_t free_end =
            read_u16(bytes.data() + table_start);
        offsets.push_back(free_end);
        if (free_end < 14 || free_end > table_start) {
            add(ViolationCode::btree_record_offset_invalid, tree,
                node.node_offset + table_start,
                "free-space offset is outside the record area", node.number,
                kNoRecord);
        }

        node.records.resize(node.num_records);
        for (std::uint16_t i = 0; i < node.num_records; ++i) {
            const std::uint16_t start = offsets[i];
            const std::uint16_t end = offsets[i + 1];
            if (start < 14 || start > table_start || end > table_start ||
                end < 14) {
                continue;
            }
            if (i > 0 && start < offsets[i - 1]) {
                add(ViolationCode::btree_record_overlap, tree,
                    node.node_offset + node_size -
                        static_cast<std::uint32_t>(i + 1U) * 2U,
                    "record " + decimal_value(i) +
                        " starts before the preceding record",
                    node.number, i);
                continue;
            }
            if (start > end || (start == end && i + 1 < offsets.size())) {
                add(ViolationCode::btree_record_overlap, tree,
                    node.node_offset + node_size -
                        static_cast<std::uint32_t>(i + 1U) * 2U,
                    "record " + decimal_value(i) +
                        " has a reversed or zero-length interval",
                    node.number, i);
                continue;
            }
            node.records[i].start = start;
            node.records[i].end = end;
            node.records[i].valid = true;
        }
        if (node.number == 0 && offsets[0] != 14) {
            add(ViolationCode::btree_header_invalid, tree,
                node.node_offset,
                "header node's first record does not start at offset 14",
                0, 0);
        }
    }

    void validate_node_heights(const TreeScan& scan, TreeKind tree) {
        for (const NodeInfo& node : scan.nodes) {
            if (!node.read || node.blank) {
                continue;
            }
            if (node.number == 0) {
                if (node.kind != kBtHeaderNode || node.height != 0) {
                    add(ViolationCode::btree_height_invalid, tree,
                        node.node_offset + 9,
                        "header node has a non-header kind or non-zero height",
                        node.number);
                }
                continue;
            }
            if (node.kind == kBtHeaderNode) {
                add(ViolationCode::btree_node_kind_invalid, tree,
                    node.node_offset + 8,
                    "non-zero node is marked as a B-tree header", node.number);
            } else if (node.kind == kBtLeafNode) {
                if (node.height != 1) {
                    add(ViolationCode::btree_height_invalid, tree,
                        node.node_offset + 9,
                        "leaf node height is not 1", node.number);
                }
            } else if (node.kind == kBtIndexNode) {
                if (node.height == 0 || node.height > scan.header.tree_depth) {
                    add(ViolationCode::btree_height_invalid, tree,
                        node.node_offset + 9,
                        "index node height is inconsistent with tree depth",
                        node.number);
                }
            } else if (node.kind == kBtMapNode) {
                if (node.height != 0) {
                    add(ViolationCode::btree_height_invalid, tree,
                        node.node_offset + 9,
                        "map node height is not zero", node.number);
                }
            } else {
                add(ViolationCode::btree_node_kind_invalid, tree,
                    node.node_offset + 8, "unknown B-tree node kind",
                    node.number);
            }
        }

        if (scan.header.root_node < scan.nodes.size()) {
            const NodeInfo& root = scan.nodes[scan.header.root_node];
            if (root.read && !root.blank) {
                if (root.kind == kBtLeafNode &&
                    scan.header.tree_depth != 1) {
                    add(ViolationCode::btree_height_invalid, tree,
                        scan.header.record_offset,
                        "tree depth does not match a leaf root", kNoNode);
                }
                if (root.kind == kBtIndexNode &&
                    scan.header.tree_depth < 2) {
                    add(ViolationCode::btree_height_invalid, tree,
                        scan.header.record_offset,
                        "tree depth does not match an index root", kNoNode);
                }
                if (root.height != scan.header.tree_depth) {
                    add(ViolationCode::btree_height_invalid, tree,
                        root.node_offset + 9,
                        "root node height differs from the header tree depth",
                        root.number);
                }
            }
        }
    }

    void validate_node_links(const TreeScan& scan, TreeKind tree) {
        for (const NodeInfo& node : scan.nodes) {
            if (!node.read || node.blank) {
                continue;
            }
            if (node.number == 0 &&
                (node.f_link != 0 || node.b_link != 0)) {
                add(ViolationCode::btree_node_link_invalid, tree,
                    node.node_offset,
                    "header node must not participate in a node chain",
                    node.number);
            }
            if (node.f_link != 0) {
                if (node.f_link >= scan.nodes.size()) {
                    add(ViolationCode::btree_node_link_invalid, tree,
                        node.node_offset,
                        "fLink points outside totalNodes", node.number);
                } else if (scan.nodes[node.f_link].read &&
                           !scan.nodes[node.f_link].blank) {
                    const NodeInfo& next = scan.nodes[node.f_link];
                    if (next.b_link != node.number) {
                        add(ViolationCode::btree_link_mismatch, tree,
                            node.node_offset,
                            "fLink target's bLink does not point back",
                            node.number);
                    }
                    if (next.height != node.height) {
                        add(ViolationCode::btree_link_mismatch, tree,
                            node.node_offset,
                            "fLink joins nodes at different heights",
                            node.number);
                    }
                }
            }
            if (node.b_link != 0) {
                if (node.b_link >= scan.nodes.size()) {
                    add(ViolationCode::btree_node_link_invalid, tree,
                        node.node_offset + 4,
                        "bLink points outside totalNodes", node.number);
                } else if (scan.nodes[node.b_link].read &&
                           !scan.nodes[node.b_link].blank) {
                    const NodeInfo& previous = scan.nodes[node.b_link];
                    if (previous.f_link != node.number) {
                        add(ViolationCode::btree_link_mismatch, tree,
                            node.node_offset + 4,
                            "bLink target's fLink does not point back",
                            node.number);
                    }
                    if (previous.height != node.height) {
                        add(ViolationCode::btree_link_mismatch, tree,
                            node.node_offset + 4,
                            "bLink joins nodes at different heights",
                            node.number);
                    }
                }
            }
        }
        detect_link_cycles(scan, tree, true);
        detect_link_cycles(scan, tree, false);
    }

    void detect_link_cycles(const TreeScan& scan, TreeKind tree,
                            bool forward) {
        std::vector<std::uint8_t> state(scan.nodes.size(), 0);
        auto next_of = [&](const NodeInfo& node) -> std::uint32_t {
            return forward ? node.f_link : node.b_link;
        };
        for (std::size_t start = 0; start < scan.nodes.size(); ++start) {
            if (state[start] != 0 || !scan.nodes[start].read ||
                scan.nodes[start].blank) {
                continue;
            }
            std::vector<std::uint32_t> stack;
            stack.push_back(static_cast<std::uint32_t>(start));
            while (!stack.empty()) {
                const std::uint32_t current = stack.back();
                if (state[current] == 0) {
                    state[current] = 1;
                }
                const std::uint32_t next =
                    next_of(scan.nodes[current]);
                if (next == 0 || next >= scan.nodes.size()) {
                    state[current] = 2;
                    stack.pop_back();
                    continue;
                }
                if (!scan.nodes[next].read || scan.nodes[next].blank) {
                    state[current] = 2;
                    stack.pop_back();
                    continue;
                }
                if (state[next] == 1) {
                    add(ViolationCode::btree_node_link_cycle, tree,
                        scan.nodes[current].node_offset +
                            (forward ? 0U : 4U),
                        std::string(forward ? "fLink" : "bLink") +
                            " chain forms a node cycle", current);
                    state[current] = 2;
                    stack.pop_back();
                    continue;
                }
                if (state[next] == 2) {
                    state[current] = 2;
                    stack.pop_back();
                    continue;
                }
                stack.push_back(next);
            }
        }
    }

    bool load_node(const TreeScan& scan, std::uint32_t number,
                   std::vector<std::uint8_t>& bytes) const {
        if (scan.group == nullptr || number >= scan.nodes.size()) {
            return false;
        }
        ForkReader reader(image_, image_size_, scan.group->fork.extents,
                          primary_block_size());
        return reader.read(
            static_cast<std::uint64_t>(number) * scan.header.node_size,
            scan.header.node_size, bytes, nullptr);
    }

    struct ParsedKey {
        bool valid = false;
        std::uint16_t length = 0;
        std::uint32_t parent_or_file_id = 0;
        std::uint32_t key_start_block = 0;
        std::uint16_t name_length = 0;
        std::uint8_t fork_type = 0;
        std::uint32_t total_size = 0;
    };

    static bool catalog_key_candidate(std::uint16_t length) {
        return length >= 6 && length <= 516 &&
               ((length - 6U) % 2U) == 0;
    }

    ParsedKey parse_key(const std::uint8_t* record, std::uint16_t length,
                        TreeKind tree) const {
        ParsedKey key;
        if (length < 2) {
            return key;
        }
        key.length = read_u16(record);
        key.total_size = static_cast<std::uint32_t>(key.length) + 2U;
        if (key.total_size > length) {
            return key;
        }
        if (tree == TreeKind::catalog) {
            if (!catalog_key_candidate(key.length)) {
                return key;
            }
            key.parent_or_file_id = read_u32(record + 2);
            if (key.total_size < 8) {
                return key;
            }
            key.name_length = read_u16(record + 6);
            if (static_cast<std::uint32_t>(key.length) !=
                6U + static_cast<std::uint32_t>(key.name_length) * 2U) {
                return key;
            }
        } else if (tree == TreeKind::extents_overflow) {
            if (key.length != 10 || key.total_size > length) {
                return key;
            }
            key.fork_type = record[2];
            key.parent_or_file_id = read_u32(record + 4);
            key.key_start_block = read_u32(record + 8);
        } else {
            return key;
        }
        key.valid = true;
        return key;
    }

    static bool catalog_name_starts_with(const std::uint8_t* record,
                                         const char* prefix) {
        const std::uint16_t name_length = read_u16(record + 6);
        std::size_t prefix_length = 0;
        while (prefix[prefix_length] != '\0') {
            ++prefix_length;
        }
        if (name_length < prefix_length) {
            return false;
        }
        for (std::size_t i = 0; i < prefix_length; ++i) {
            if (read_u16(record + 8 + i * 2) !=
                static_cast<std::uint16_t>(prefix[i])) {
                return false;
            }
        }
        return true;
    }

    bool record_child_node(const TreeScan& scan, TreeKind tree,
                           const NodeInfo& node, const RecordSpan& span,
                           const std::uint8_t* bytes,
                           std::uint32_t& child, std::uint64_t& child_offset,
                           const char*& reason) const {
        if (!span.valid || span.start >= span.end ||
            static_cast<std::uint32_t>(span.end - span.start) < 4) {
            reason = "index record is too short";
            return false;
        }
        const std::uint32_t record_size =
            static_cast<std::uint32_t>(span.end - span.start);
        const ParsedKey key =
            parse_key(bytes + span.start, static_cast<std::uint16_t>(
                                              std::min<std::uint32_t>(
                                                  record_size, 0xFFFFU)),
                      tree);
        if (!key.valid || key.total_size > record_size - 4U) {
            reason = "index record contains a malformed key";
            return false;
        }
        child = read_u32(bytes + span.end - 4);
        child_offset =
            node.node_offset + static_cast<std::uint64_t>(span.end - 4);
        if (child >= scan.nodes.size()) {
            reason = "index child node is outside totalNodes";
            return false;
        }
        return true;
    }

    void validate_index_traversal(const TreeScan& scan, TreeKind tree) {
        if (scan.header.root_node >= scan.nodes.size()) {
            return;
        }
        struct Frame {
            std::uint32_t node = 0;
            std::uint32_t expected_height = 0;
            std::vector<std::uint32_t> children;
            std::size_t child_index = 0;
            bool entered = false;
        };
        std::vector<std::uint8_t> state(scan.nodes.size(), 0);
        std::vector<Frame> stack;
        Frame root;
        root.node = scan.header.root_node;
        root.expected_height = scan.header.tree_depth;
        stack.push_back(std::move(root));
        state[scan.header.root_node] = 1;

        while (!stack.empty()) {
            Frame& frame = stack.back();
            const NodeInfo& node = scan.nodes[frame.node];
            if (!frame.entered) {
                frame.entered = true;
                if (!node.read || node.blank) {
                    add(ViolationCode::btree_node_out_of_range, tree,
                        scan.group != nullptr
                            ? scan.group->fork.source_offset
                            : 0,
                        "reachable B-tree node is missing or blank",
                        frame.node);
                    state[frame.node] = 2;
                    stack.pop_back();
                    continue;
                }
                if (node.height != frame.expected_height) {
                    add(ViolationCode::btree_height_invalid, tree,
                        node.node_offset + 9,
                        "reachable node height " +
                            decimal_value(node.height) + " does not match " +
                            decimal_value(frame.expected_height),
                        frame.node);
                }
                if (node.kind == kBtLeafNode) {
                    if (frame.expected_height != 1) {
                        add(ViolationCode::btree_height_invalid, tree,
                            node.node_offset + 9,
                            "leaf is reached at a non-leaf tree height",
                            frame.node);
                    }
                    state[frame.node] = 2;
                    stack.pop_back();
                    continue;
                }
                if (node.kind != kBtIndexNode) {
                    add(ViolationCode::btree_node_kind_invalid, tree,
                        node.node_offset + 8,
                        "reachable non-leaf node is not an index node",
                        frame.node);
                    state[frame.node] = 2;
                    stack.pop_back();
                    continue;
                }
                if (frame.expected_height < 2) {
                    add(ViolationCode::btree_height_invalid, tree,
                        node.node_offset + 9,
                        "index node is reached at height 1", frame.node);
                }
                std::vector<std::uint8_t> bytes;
                if (!load_node(scan, frame.node, bytes)) {
                    add(ViolationCode::btree_node_out_of_range, tree,
                        node.node_offset,
                        "index node bytes cannot be read", frame.node);
                    state[frame.node] = 2;
                    stack.pop_back();
                    continue;
                }
                frame.children.reserve(node.records.size());
                for (std::uint16_t i = 0; i < node.records.size(); ++i) {
                    const RecordSpan& span = node.records[i];
                    if (!span.valid) {
                        continue;
                    }
                    std::uint32_t child = 0;
                    std::uint64_t child_offset = 0;
                    const char* reason = nullptr;
                    if (!record_child_node(scan, tree, node, span,
                                           bytes.data(), child, child_offset,
                                           reason)) {
                        add(ViolationCode::btree_record_malformed, tree,
                            node.node_offset + span.start,
                            reason != nullptr ? reason
                                              : "invalid index record",
                            frame.node, i);
                        continue;
                    }
                    if (child == frame.node) {
                        add(ViolationCode::btree_index_cycle, tree,
                            child_offset,
                            "index record points to itself", frame.node, i);
                        frame.children.push_back(child);
                        continue;
                    }
                    if (state[child] == 1) {
                        add(ViolationCode::btree_index_cycle, tree,
                            child_offset,
                            "index child graph forms a cycle", frame.node, i);
                        frame.children.push_back(child);
                        continue;
                    }
                    if (state[child] == 2) {
                        add(ViolationCode::btree_index_multi_parent, tree,
                            child_offset,
                            "index child has more than one parent", frame.node,
                            i);
                        continue;
                    }
                    frame.children.push_back(child);
                }
            }
            if (frame.child_index >= frame.children.size()) {
                state[frame.node] = 2;
                stack.pop_back();
                continue;
            }
            const std::uint32_t child = frame.children[frame.child_index++];
            if (state[child] != 0) {
                continue;
            }
            Frame next;
            next.node = child;
            next.expected_height = frame.expected_height - 1U;
            state[child] = 1;
            stack.push_back(std::move(next));
        }
    }

    void validate_leaf_chain(const TreeScan& scan, TreeKind tree) {
        if (scan.header.leaf_records == 0) {
            return;
        }
        const std::uint32_t first = scan.header.first_leaf_node;
        const std::uint32_t last = scan.header.last_leaf_node;
        if (first >= scan.nodes.size() || last >= scan.nodes.size()) {
            return;
        }
        std::vector<std::uint8_t> seen(scan.nodes.size(), 0);
        std::uint32_t current = first;
        std::uint64_t records = 0;
        bool reached_last = false;
        while (current != 0 && current < scan.nodes.size() &&
               !seen[current]) {
            seen[current] = 1;
            const NodeInfo& node = scan.nodes[current];
            if (!node.read || node.blank || node.kind != kBtLeafNode) {
                add(ViolationCode::btree_link_mismatch, tree,
                    node.node_offset,
                    "firstLeaf fLink chain encounters a non-leaf node",
                    current);
                break;
            }
            records += node.num_records;
            if (current == last) {
                reached_last = true;
            }
            current = node.f_link;
        }
        if (!reached_last) {
            add(ViolationCode::btree_link_mismatch, tree,
                scan.header.record_offset + 14,
                "fLink chain does not reach lastLeafNode", kNoNode);
        }
        if (records != scan.header.leaf_records) {
            add(ViolationCode::btree_record_count_mismatch, tree,
                scan.header.record_offset + 6,
                "header leafRecords=" +
                    decimal_value(scan.header.leaf_records) +
                    " but the leaf chain contains " +
                    decimal_value(records), kNoNode);
        }
        if (scan.nodes[first].b_link != 0) {
            add(ViolationCode::btree_link_mismatch, tree,
                scan.nodes[first].node_offset + 4,
                "firstLeafNode has a non-zero bLink", first);
        }
        if (scan.nodes[last].f_link != 0) {
            add(ViolationCode::btree_link_mismatch, tree,
                scan.nodes[last].node_offset,
                "lastLeafNode has a non-zero fLink", last);
        }
    }

    void parse_extents_records(const TreeScan& scan) {
        for (const NodeInfo& node : scan.nodes) {
            if (!node.read || node.blank || node.kind != kBtLeafNode) {
                continue;
            }
            std::vector<std::uint8_t> bytes;
            if (!load_node(scan, node.number, bytes)) {
                continue;
            }
            for (std::uint16_t i = 0; i < node.records.size(); ++i) {
                const RecordSpan& span = node.records[i];
                if (!span.valid) {
                    continue;
                }
                const std::uint32_t record_size =
                    static_cast<std::uint32_t>(span.end - span.start);
                const ParsedKey key =
                    parse_key(bytes.data() + span.start,
                              static_cast<std::uint16_t>(
                                  std::min<std::uint32_t>(record_size,
                                                          0xFFFFU)),
                              TreeKind::extents_overflow);
                const std::uint64_t record_offset =
                    node.node_offset + span.start;
                if (!key.valid || key.total_size + 64U > record_size) {
                    add(ViolationCode::btree_record_malformed,
                        TreeKind::extents_overflow, record_offset,
                        "extents overflow leaf record has a malformed key "
                        "or data record", node.number, i);
                    continue;
                }
                if (key.fork_type != kForkTypeData &&
                    key.fork_type != kForkTypeResource) {
                    add(ViolationCode::extent_overflow_invalid,
                        TreeKind::extents_overflow, record_offset,
                        "extent overflow key has an unknown fork type",
                        node.number, i);
                }
                if (key.parent_or_file_id == 0) {
                    add(ViolationCode::extent_overflow_invalid,
                        TreeKind::extents_overflow, record_offset,
                        "extent overflow key has fileID 0", node.number, i);
                }

                ExtentOverflowRecord overflow;
                overflow.file_id = key.parent_or_file_id;
                overflow.fork_type = key.fork_type;
                overflow.key_start_block = key.key_start_block;
                overflow.record_offset = record_offset;
                overflow.node = node.number;
                overflow.record_index = i;
                const std::uint64_t data_offset =
                    record_offset + key.total_size;
                ForkRecord validation_fork;
                validation_fork.source_offset = record_offset;
                bool any = false;
                for (std::uint32_t j = 0; j < 8; ++j) {
                    Extent extent;
                    const std::uint8_t* descriptor =
                        bytes.data() + span.start + key.total_size + j * 8;
                    extent.start = read_u32(descriptor);
                    extent.count = read_u32(descriptor + 4);
                    extent.descriptor_offset = data_offset + j * 8;
                    if (extent.count != 0) {
                        any = true;
                        validation_fork.extents.push_back(extent);
                        overflow.extents.push_back(extent);
                        validation_fork.total_blocks += extent.count;
                    }
                }
                if (!any) {
                    add(ViolationCode::extent_overflow_invalid,
                        TreeKind::extents_overflow, data_offset,
                        "extent overflow record contains no used extents",
                        node.number, i);
                    continue;
                }
                validate_fork(validation_fork, key.parent_or_file_id,
                              key.fork_type, TreeKind::extents_overflow,
                              node.number, i, false);
                for (const Extent& extent : overflow.extents) {
                    const std::uint64_t end =
                        static_cast<std::uint64_t>(extent.start) +
                        extent.count;
                    if (end > 0xFFFFFFFFULL ||
                        (primary_total_blocks() != 0 &&
                         end > primary_total_blocks())) {
                        continue;
                    }
                    ExtentUse use;
                    use.owner_id = key.parent_or_file_id;
                    use.fork_type = key.fork_type;
                    use.start = extent.start;
                    use.count = extent.count;
                    use.descriptor_offset = extent.descriptor_offset;
                    use.node = node.number;
                    use.record = i;
                    extent_uses_.push_back(use);
                }

                const std::uint64_t group_key =
                    key_for_owner(key.parent_or_file_id, key.fork_type);
                auto& group = overflow_groups_[group_key];
                group.file_id = key.parent_or_file_id;
                group.fork_type = key.fork_type;
                group.records.push_back(std::move(overflow));
            }
        }
    }

    void parse_catalog_records(const TreeScan& scan) {
        for (const NodeInfo& node : scan.nodes) {
            if (!node.read || node.blank || node.kind != kBtLeafNode) {
                continue;
            }
            std::vector<std::uint8_t> bytes;
            if (!load_node(scan, node.number, bytes)) {
                continue;
            }
            for (std::uint16_t i = 0; i < node.records.size(); ++i) {
                const RecordSpan& span = node.records[i];
                if (!span.valid) {
                    continue;
                }
                const std::uint32_t record_size =
                    static_cast<std::uint32_t>(span.end - span.start);
                const ParsedKey key =
                    parse_key(bytes.data() + span.start,
                              static_cast<std::uint16_t>(
                                  std::min<std::uint32_t>(record_size,
                                                          0xFFFFU)),
                              TreeKind::catalog);
                const std::uint64_t record_offset =
                    node.node_offset + span.start;
                if (!key.valid || key.total_size + 2U > record_size) {
                    add(ViolationCode::catalog_record_malformed,
                        TreeKind::catalog, record_offset,
                        "catalog leaf record has a malformed key or size",
                        node.number, i);
                    continue;
                }
                const std::uint64_t data_offset =
                    record_offset + key.total_size;
                const std::uint8_t* data =
                    bytes.data() + span.start + key.total_size;
                const std::uint32_t data_size =
                    record_size - key.total_size;
                const std::uint16_t record_type = read_u16(data);
                if (key.parent_or_file_id == 0) {
                    add(ViolationCode::cnid_invalid, TreeKind::catalog,
                        record_offset, "catalog key has parentID 0",
                        node.number, i);
                }

                if (record_type == kCatalogFolderRecord) {
                    if (data_size < 88) {
                        add(ViolationCode::catalog_record_malformed,
                            TreeKind::catalog, data_offset,
                            "folder record is shorter than 88 bytes",
                            node.number, i);
                        continue;
                    }
                    CatalogObject object;
                    object.is_folder = true;
                    object.indirect_inode = catalog_name_starts_with(
                        bytes.data() + span.start, "dir_");
                    object.id = read_u32(data + 8);
                    object.parent_id = key.parent_or_file_id;
                    object.flags = read_u16(data + 2);
                    object.bsd_special = read_u32(data + 44);
                    object.record_offset = record_offset;
                    object.node = node.number;
                    object.record_index = i;
                    if (object.id == 0) {
                        add(ViolationCode::cnid_invalid, TreeKind::catalog,
                            data_offset + 8,
                            "folder record has CNID 0", node.number, i);
                    }
                    catalog_objects_.push_back(object);
                    CnidEdge parent_edge;
                    parent_edge.from = object.id;
                    parent_edge.to = object.parent_id;
                    parent_edge.offset = record_offset;
                    parent_edge.node = node.number;
                    parent_edge.record = i;
                    cnid_edges_.push_back(parent_edge);
                    if (!object.indirect_inode &&
                        (object.flags & kCatalogHasLinkChain) != 0 &&
                        object.bsd_special != 0 &&
                        object.bsd_special != object.id) {
                        CnidEdge link_edge = parent_edge;
                        link_edge.to = object.bsd_special;
                        link_edge.link_edge = true;
                        cnid_edges_.push_back(link_edge);
                    }
                } else if (record_type == kCatalogFileRecord) {
                    if (data_size < 248) {
                        add(ViolationCode::catalog_record_malformed,
                            TreeKind::catalog, data_offset,
                            "file record is shorter than 248 bytes",
                            node.number, i);
                        continue;
                    }
                    CatalogObject object;
                    object.is_folder = false;
                    object.indirect_inode = catalog_name_starts_with(
                        bytes.data() + span.start, "iNode");
                    object.id = read_u32(data + 8);
                    object.parent_id = key.parent_or_file_id;
                    object.flags = read_u16(data + 2);
                    object.bsd_special = read_u32(data + 44);
                    object.fd_type = read_u32(data + 48);
                    object.fd_creator = read_u32(data + 52);
                    object.record_offset = record_offset;
                    object.node = node.number;
                    object.record_index = i;
                    if (object.id == 0) {
                        add(ViolationCode::cnid_invalid, TreeKind::catalog,
                            data_offset + 8, "file record has CNID 0",
                            node.number, i);
                    }
                    catalog_objects_.push_back(object);

                    ForkRecord data_fork =
                        parse_fork_record(data + 88, data_offset + 88);
                    ForkRecord resource_fork =
                        parse_fork_record(data + 168, data_offset + 168);
                    validate_fork(data_fork, object.id, kForkTypeData,
                                  TreeKind::catalog, node.number, i, true);
                    validate_fork(resource_fork, object.id,
                                  kForkTypeResource, TreeKind::catalog,
                                  node.number, i, true);

                    CnidEdge parent_edge;
                    parent_edge.from = object.id;
                    parent_edge.to = object.parent_id;
                    parent_edge.offset = record_offset;
                    parent_edge.node = node.number;
                    parent_edge.record = i;
                    cnid_edges_.push_back(parent_edge);
                    if (!object.indirect_inode &&
                        object.fd_type == kHardLinkFileType &&
                        object.fd_creator == kHfsPlusCreator &&
                        object.bsd_special != 0 &&
                        object.bsd_special != object.id) {
                        CnidEdge link_edge = parent_edge;
                        link_edge.to = object.bsd_special;
                        link_edge.link_edge = true;
                        cnid_edges_.push_back(link_edge);
                    }
                } else if (record_type == kCatalogFolderThreadRecord ||
                           record_type == kCatalogFileThreadRecord) {
                    if (data_size < 10) {
                        add(ViolationCode::catalog_record_malformed,
                            TreeKind::catalog, data_offset,
                            "catalog thread record is shorter than 10 bytes",
                            node.number, i);
                        continue;
                    }
                    CatalogThread thread;
                    thread.is_folder =
                        record_type == kCatalogFolderThreadRecord;
                    thread.object_id = key.parent_or_file_id;
                    thread.parent_id = read_u32(data + 4);
                    thread.name_length = read_u16(data + 8);
                    thread.record_offset = record_offset;
                    thread.node = node.number;
                    thread.record_index = i;
                    catalog_threads_.push_back(thread);
                } else {
                    add(ViolationCode::catalog_record_malformed,
                        TreeKind::catalog, data_offset,
                        "unknown HFS+ catalog record type " +
                            decimal_value(record_type),
                        node.number, i);
                }
            }
        }
    }

    void validate_catalog_threads() {
        std::unordered_map<std::uint32_t, const CatalogObject*> objects;
        for (const CatalogObject& object : catalog_objects_) {
            objects.emplace(object.id, &object);
        }
        for (const CatalogThread& thread : catalog_threads_) {
            auto found = objects.find(thread.object_id);
            if (found == objects.end()) {
                add(ViolationCode::catalog_thread_mismatch,
                    TreeKind::catalog, thread.record_offset,
                    "catalog thread references a missing object CNID " +
                        decimal_value(thread.object_id), thread.node,
                    thread.record_index);
                continue;
            }
            if (found->second->parent_id != thread.parent_id ||
                found->second->is_folder != thread.is_folder) {
                add(ViolationCode::catalog_thread_mismatch,
                    TreeKind::catalog, thread.record_offset,
                    "catalog thread does not agree with its object record",
                    thread.node, thread.record_index);
            }
        }
    }

    void apply_known_overflow_extents() {
        for (auto& entry : fork_groups_) {
            ForkGroup& group = entry.second;
            if (group.overflow_applied) {
                continue;
            }
            group.overflow_applied = true;
            auto found = overflow_groups_.find(entry.first);
            if (found == overflow_groups_.end()) {
                continue;
            }
            std::vector<ExtentOverflowRecord>& records = found->second.records;
            std::sort(records.begin(), records.end(),
                      [](const ExtentOverflowRecord& left,
                         const ExtentOverflowRecord& right) {
                          return left.key_start_block <
                                 right.key_start_block;
                      });
            std::uint64_t expected = 0;
            for (const Extent& extent : group.fork.extents) {
                expected = saturating_add(expected, extent.count);
            }
            for (const ExtentOverflowRecord& record : records) {
                if (record.key_start_block != expected) {
                    add(ViolationCode::extent_overflow_invalid,
                        TreeKind::extents_overflow,
                        record.record_offset,
                        "overflow key startBlock=" +
                            decimal_value(record.key_start_block) +
                            ", expected " + decimal_value(expected),
                        record.node, record.record_index);
                }
                for (const Extent& extent : record.extents) {
                    group.fork.extents.push_back(extent);
                    expected = saturating_add(expected, extent.count);
                }
            }
        }
    }

    void validate_fork_block_counts() {
        for (const auto& entry : fork_groups_) {
            const ForkGroup& group = entry.second;
            if (group.fork.total_blocks == 0) {
                continue;
            }
            std::uint64_t sum = 0;
            for (const Extent& extent : group.fork.extents) {
                sum = saturating_add(sum, extent.count);
            }
            if (sum != group.fork.total_blocks) {
                add(ViolationCode::fork_block_count_mismatch,
                    group.source_tree, group.fork.source_offset,
                    "fork declares " + decimal_value(group.fork.total_blocks) +
                        " blocks but inline and overflow extents contain " +
                        decimal_value(sum),
                    group.source_node, group.source_record);
            }
            const std::uint64_t capacity =
                sum > std::numeric_limits<std::uint64_t>::max() /
                          std::max(primary_block_size(), 1U)
                    ? std::numeric_limits<std::uint64_t>::max()
                    : sum *
                          static_cast<std::uint64_t>(
                              std::max(primary_block_size(), 1U));
            if (sum != 0 && group.fork.logical_size > capacity) {
                add(ViolationCode::fork_extent_invalid, group.source_tree,
                    group.fork.source_offset,
                    "fork logical size exceeds its allocated extents",
                    group.source_node, group.source_record,
                    Severity::warning);
            }
        }
    }

    void check_extent_aliases() {
        std::vector<const ExtentUse*> uses;
        uses.reserve(extent_uses_.size());
        for (const ExtentUse& use : extent_uses_) {
            if (use.count != 0) {
                uses.push_back(&use);
            }
        }
        std::sort(uses.begin(), uses.end(),
                  [](const ExtentUse* left, const ExtentUse* right) {
                      if (left->start != right->start) {
                          return left->start < right->start;
                      }
                      return left->descriptor_offset <
                             right->descriptor_offset;
                  });
        std::vector<const ExtentUse*> active;
        for (const ExtentUse* use : uses) {
            const std::uint64_t end =
                static_cast<std::uint64_t>(use->start) + use->count;
            std::vector<const ExtentUse*> still_active;
            for (const ExtentUse* other : active) {
                const std::uint64_t other_end =
                    static_cast<std::uint64_t>(other->start) + other->count;
                if (other_end > use->start) {
                    still_active.push_back(other);
                    if (other->owner_id != use->owner_id &&
                        static_cast<std::uint64_t>(other->start) < end &&
                        use->start < other_end) {
                        add(ViolationCode::extent_alias,
                            TreeKind::catalog, use->descriptor_offset,
                            "physical blocks [" + decimal_value(use->start) +
                                ", " + decimal_value(end) +
                                ") for file CNID " +
                                decimal_value(use->owner_id) +
                                " overlap blocks [" +
                                decimal_value(other->start) + ", " +
                                decimal_value(other_end) + ") for file CNID " +
                                decimal_value(other->owner_id),
                            use->node, use->record);
                    }
                }
            }
            active.swap(still_active);
            active.push_back(use);
        }
    }

    void check_cnid_cycles() {
        std::unordered_map<std::uint32_t, std::vector<const CnidEdge*>>
            adjacency;
        std::vector<std::uint32_t> nodes;
        for (const CnidEdge& edge : cnid_edges_) {
            if (adjacency[edge.from].empty()) {
                nodes.push_back(edge.from);
            }
            adjacency[edge.from].push_back(&edge);
            if (adjacency.find(edge.to) == adjacency.end()) {
                adjacency[edge.to];
            }
        }
        std::unordered_map<std::uint32_t, std::uint8_t> state;
        for (std::uint32_t node : nodes) {
            state[node] = 0;
        }
        struct Frame {
            std::uint32_t node = 0;
            std::size_t next = 0;
        };
        for (std::uint32_t start : nodes) {
            if (state[start] != 0) {
                continue;
            }
            std::vector<Frame> stack;
            state[start] = 1;
            stack.push_back({start, 0});
            while (!stack.empty()) {
                Frame& frame = stack.back();
                auto found = adjacency.find(frame.node);
                if (found == adjacency.end() ||
                    frame.next >= found->second.size()) {
                    state[frame.node] = 2;
                    stack.pop_back();
                    continue;
                }
                const CnidEdge* edge = found->second[frame.next++];
                const std::uint8_t target_state = state[edge->to];
                if (target_state == 1) {
                    std::ostringstream path;
                    for (const Frame& entry : stack) {
                        path << entry.node << " -> ";
                    }
                    path << edge->to;
                    add(ViolationCode::cnid_cycle, TreeKind::catalog,
                        edge->offset,
                        std::string(edge->link_edge ? "hard-link" : "parent") +
                            " CNID edge closes a cycle: " + path.str(),
                        edge->node, edge->record);
                } else if (target_state == 0) {
                    state[edge->to] = 1;
                    stack.push_back({edge->to, 0});
                }
            }
        }
    }

    VolumeHeader primary_;
    std::map<std::uint64_t, ForkGroup> fork_groups_;
    std::map<std::uint64_t, OverflowGroup> overflow_groups_;
    std::vector<ExtentUse> extent_uses_;
    std::vector<CatalogObject> catalog_objects_;
    std::vector<CatalogThread> catalog_threads_;
    std::vector<CnidEdge> cnid_edges_;
    const std::uint8_t* image_ = nullptr;
    std::uint64_t image_size_ = 0;
    ScanOptions options_;
    ScanResult result_;
    std::unordered_set<std::uint64_t> reported_;
};

} // namespace

bool ScanResult::has_errors() const noexcept {
    for (const Violation& violation : violations) {
        if (violation.severity == Severity::error) {
            return true;
        }
    }
    return false;
}

const Violation* ScanResult::first(ViolationCode code) const noexcept {
    for (const Violation& violation : violations) {
        if (violation.code == code) {
            return &violation;
        }
    }
    return nullptr;
}

const char* to_string(ViolationCode code) noexcept {
    switch (code) {
    case ViolationCode::none:
        return "none";
    case ViolationCode::io_error:
        return "io_error";
    case ViolationCode::image_truncated:
        return "image_truncated";
    case ViolationCode::volume_signature_invalid:
        return "volume_signature_invalid";
    case ViolationCode::volume_version_invalid:
        return "volume_version_invalid";
    case ViolationCode::volume_geometry_invalid:
        return "volume_geometry_invalid";
    case ViolationCode::volume_header_out_of_range:
        return "volume_header_out_of_range";
    case ViolationCode::volume_header_mismatch:
        return "volume_header_mismatch";
    case ViolationCode::btree_header_invalid:
        return "btree_header_invalid";
    case ViolationCode::btree_node_out_of_range:
        return "btree_node_out_of_range";
    case ViolationCode::btree_node_kind_invalid:
        return "btree_node_kind_invalid";
    case ViolationCode::btree_height_invalid:
        return "btree_height_invalid";
    case ViolationCode::btree_record_count_invalid:
        return "btree_record_count_invalid";
    case ViolationCode::btree_record_offset_invalid:
        return "btree_record_offset_invalid";
    case ViolationCode::btree_record_overlap:
        return "btree_record_overlap";
    case ViolationCode::btree_node_link_invalid:
        return "btree_node_link_invalid";
    case ViolationCode::btree_node_link_cycle:
        return "btree_node_link_cycle";
    case ViolationCode::btree_link_mismatch:
        return "btree_link_mismatch";
    case ViolationCode::btree_index_cycle:
        return "btree_index_cycle";
    case ViolationCode::btree_index_multi_parent:
        return "btree_index_multi_parent";
    case ViolationCode::btree_record_malformed:
        return "btree_record_malformed";
    case ViolationCode::btree_record_count_mismatch:
        return "btree_record_count_mismatch";
    case ViolationCode::fork_extent_invalid:
        return "fork_extent_invalid";
    case ViolationCode::fork_extent_wrap:
        return "fork_extent_wrap";
    case ViolationCode::fork_extent_out_of_range:
        return "fork_extent_out_of_range";
    case ViolationCode::fork_block_count_mismatch:
        return "fork_block_count_mismatch";
    case ViolationCode::extent_overflow_invalid:
        return "extent_overflow_invalid";
    case ViolationCode::extent_alias:
        return "extent_alias";
    case ViolationCode::catalog_record_malformed:
        return "catalog_record_malformed";
    case ViolationCode::catalog_thread_mismatch:
        return "catalog_thread_mismatch";
    case ViolationCode::cnid_invalid:
        return "cnid_invalid";
    case ViolationCode::cnid_cycle:
        return "cnid_cycle";
    case ViolationCode::resource_limit:
        return "resource_limit";
    }
    return "unknown";
}

const char* to_string(TreeKind tree) noexcept {
    switch (tree) {
    case TreeKind::none:
        return "none";
    case TreeKind::volume_header:
        return "volume_header";
    case TreeKind::catalog:
        return "catalog";
    case TreeKind::extents_overflow:
        return "extents_overflow";
    }
    return "unknown";
}

Scanner::Scanner(ScanOptions options) : options_(options) {}

ScanResult Scanner::scan(const std::vector<std::uint8_t>& image) const {
    return scan(image.data(), image.size());
}

ScanResult Scanner::scan(const std::uint8_t* data,
                         std::size_t size) const {
    ScannerImpl impl(data, static_cast<std::uint64_t>(size), options_);
    return impl.run();
}

ScanResult Scanner::scan_file(const std::string& path) const {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        ScanResult result;
        Violation violation;
        violation.code = ViolationCode::io_error;
        violation.tree = TreeKind::none;
        violation.detail = "unable to open image file: " + path;
        result.violations.push_back(std::move(violation));
        return result;
    }
    const std::ifstream::pos_type end = stream.tellg();
    if (end < 0) {
        ScanResult result;
        Violation violation;
        violation.code = ViolationCode::io_error;
        violation.tree = TreeKind::none;
        violation.detail = "unable to determine image file size: " + path;
        result.violations.push_back(std::move(violation));
        return result;
    }
    const std::uint64_t size = static_cast<std::uint64_t>(end);
    if (size > static_cast<std::uint64_t>(
                   std::numeric_limits<std::size_t>::max())) {
        ScanResult result;
        Violation violation;
        violation.code = ViolationCode::resource_limit;
        violation.tree = TreeKind::none;
        violation.detail = "image file is too large for this host";
        result.violations.push_back(std::move(violation));
        return result;
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(size));
    stream.seekg(0, std::ios::beg);
    if (size != 0 &&
        !stream.read(reinterpret_cast<char*>(image.data()),
                     static_cast<std::streamsize>(size))) {
        ScanResult result;
        Violation violation;
        violation.code = ViolationCode::io_error;
        violation.tree = TreeKind::none;
        violation.detail = "unable to read image file: " + path;
        result.violations.push_back(std::move(violation));
        return result;
    }
    return scan(image);
}

ScanResult scan(const std::vector<std::uint8_t>& image,
                const ScanOptions& options) {
    return Scanner(options).scan(image);
}

ScanResult scan(const std::uint8_t* data, std::size_t size,
                const ScanOptions& options) {
    return Scanner(options).scan(data, size);
}

ScanResult scan_file(const std::string& path, const ScanOptions& options) {
    return Scanner(options).scan_file(path);
}

} // namespace hfs_guard
