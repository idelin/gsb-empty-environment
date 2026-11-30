#ifndef EXT4_EXTENT_TREE_HPP
#define EXT4_EXTENT_TREE_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ext4 {

inline constexpr std::uint16_t kExtentMagic = 0xF30A;
inline constexpr std::size_t kExtentHeaderSize = 12;
inline constexpr std::size_t kExtentIndexSize = 12;
inline constexpr std::size_t kExtentSize = 12;
inline constexpr std::size_t kInodeBlockSize = 60;
inline constexpr std::uint16_t kRootMaxEntries = 4;
inline constexpr std::uint32_t kInitializedMaxLength = 32768;
inline constexpr std::uint32_t kUnwrittenMaxLength = 32767;
inline constexpr std::uint64_t kMaxPhysicalBlock = (std::uint64_t{1} << 48U) - 1U;
inline constexpr std::uint64_t kMaxLogicalEnd = std::uint64_t{1} << 32U;

struct ext4_extent_header {
    std::uint16_t eh_magic{kExtentMagic};
    std::uint16_t eh_entries{0};
    std::uint16_t eh_max{0};
    std::uint16_t eh_depth{0};
    std::uint32_t eh_generation{0};
};

struct ext4_extent_idx {
    std::uint32_t ei_block{0};
    std::uint16_t ei_leaf_lo{0};
    std::uint16_t ei_leaf_hi{0};
    std::uint16_t ei_unused{0};
};

struct ext4_extent {
    std::uint32_t ee_block{0};
    std::uint16_t ee_len{0};
    std::uint16_t ee_start_hi{0};
    std::uint32_t ee_start_lo{0};
};

static_assert(sizeof(ext4_extent_header) == kExtentHeaderSize,
              "ext4_extent_header must be 12 bytes");
static_assert(sizeof(ext4_extent_idx) == kExtentIndexSize,
              "ext4_extent_idx must be 12 bytes");
static_assert(sizeof(ext4_extent) == kExtentSize,
              "ext4_extent must be 12 bytes");

using ExtentHeader = ext4_extent_header;

struct ExtentIndex {
    std::uint32_t logical_block{0};
    std::uint64_t leaf_block{0};
};

struct Extent {
    std::uint32_t logical_block{0};
    std::uint64_t physical_block{0};
    std::uint32_t length{0};
    bool unwritten{false};

    [[nodiscard]] std::uint64_t logical_end() const noexcept {
        return static_cast<std::uint64_t>(logical_block) + length;
    }

    [[nodiscard]] std::uint64_t physical_end() const noexcept {
        return physical_block + length;
    }

    friend bool operator==(const Extent& lhs, const Extent& rhs) noexcept {
        return lhs.logical_block == rhs.logical_block &&
               lhs.physical_block == rhs.physical_block &&
               lhs.length == rhs.length && lhs.unwritten == rhs.unwritten;
    }

    friend bool operator!=(const Extent& lhs, const Extent& rhs) noexcept {
        return !(lhs == rhs);
    }
};

struct PhysicalRange {
    std::uint64_t physical_block{0};
    std::uint32_t block_count{0};

    friend bool operator==(const PhysicalRange& lhs,
                           const PhysicalRange& rhs) noexcept {
        return lhs.physical_block == rhs.physical_block &&
               lhs.block_count == rhs.block_count;
    }
};

struct BlockImage {
    std::uint64_t block{0};
    std::vector<std::uint8_t> data;
};

enum class StatusCode {
    ok = 0,
    invalid_argument,
    overlap,
    not_found,
    no_space,
    corrupt,
    io_error
};

struct Status {
    StatusCode code{StatusCode::ok};
    std::string message;

    [[nodiscard]] bool ok() const noexcept { return code == StatusCode::ok; }

    explicit operator bool() const noexcept { return ok(); }

    static Status success() { return Status{}; }

    static Status failure(StatusCode code, std::string message) {
        Status result;
        result.code = code;
        result.message = std::move(message);
        return result;
    }
};

inline bool valid_extent_length(const Extent& extent) noexcept {
    if (extent.unwritten) {
        return extent.length > 0U && extent.length <= kUnwrittenMaxLength;
    }
    return extent.length > 0U && extent.length <= kInitializedMaxLength;
}

namespace detail {

inline void store_le16(std::uint8_t* out, std::uint16_t value) noexcept {
    out[0] = static_cast<std::uint8_t>(value & 0xFFU);
    out[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

inline void store_le32(std::uint8_t* out, std::uint32_t value) noexcept {
    out[0] = static_cast<std::uint8_t>(value & 0xFFU);
    out[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    out[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    out[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

inline std::uint16_t load_le16(const std::uint8_t* in) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(in[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(in[1]) << 8U));
}

inline std::uint32_t load_le32(const std::uint8_t* in) noexcept {
    return static_cast<std::uint32_t>(
        static_cast<std::uint32_t>(in[0]) |
        (static_cast<std::uint32_t>(in[1]) << 8U) |
        (static_cast<std::uint32_t>(in[2]) << 16U) |
        (static_cast<std::uint32_t>(in[3]) << 24U));
}

inline bool physical_range_fits(std::uint64_t start,
                                std::uint32_t length) noexcept {
    return start <= kMaxPhysicalBlock &&
           static_cast<std::uint64_t>(length) <=
               (kMaxPhysicalBlock + std::uint64_t{1}) - start;
}

inline bool logical_range_fits(std::uint32_t start,
                               std::uint32_t length) noexcept {
    return static_cast<std::uint64_t>(length) <=
           kMaxLogicalEnd - static_cast<std::uint64_t>(start);
}

}  // namespace detail

inline std::array<std::uint8_t, kExtentHeaderSize> encode_extent_header(
    const ext4_extent_header& header) noexcept {
    std::array<std::uint8_t, kExtentHeaderSize> out{};
    detail::store_le16(out.data(), header.eh_magic);
    detail::store_le16(out.data() + 2U, header.eh_entries);
    detail::store_le16(out.data() + 4U, header.eh_max);
    detail::store_le16(out.data() + 6U, header.eh_depth);
    detail::store_le32(out.data() + 8U, header.eh_generation);
    return out;
}

inline bool decode_extent_header(const std::uint8_t* raw,
                                 std::size_t size,
                                 ext4_extent_header& header) noexcept {
    if (raw == nullptr || size < kExtentHeaderSize) {
        return false;
    }
    header.eh_magic = detail::load_le16(raw);
    header.eh_entries = detail::load_le16(raw + 2U);
    header.eh_max = detail::load_le16(raw + 4U);
    header.eh_depth = detail::load_le16(raw + 6U);
    header.eh_generation = detail::load_le32(raw + 8U);
    return header.eh_magic == kExtentMagic;
}

inline bool to_disk_extent_index(const ExtentIndex& index,
                                 ext4_extent_idx& disk) noexcept {
    if (index.leaf_block > kMaxPhysicalBlock) {
        return false;
    }
    disk.ei_block = index.logical_block;
    disk.ei_leaf_lo =
        static_cast<std::uint16_t>(index.leaf_block & 0xFFFFU);
    disk.ei_leaf_hi =
        static_cast<std::uint16_t>((index.leaf_block >> 32U) & 0xFFFFU);
    disk.ei_unused = 0;
    return true;
}

inline bool from_disk_extent_index(const ext4_extent_idx& disk,
                                   ExtentIndex& index) noexcept {
    index.logical_block = disk.ei_block;
    index.leaf_block = static_cast<std::uint64_t>(disk.ei_leaf_lo) |
                       (static_cast<std::uint64_t>(disk.ei_leaf_hi) << 32U);
    return index.leaf_block <= kMaxPhysicalBlock;
}

inline std::array<std::uint8_t, kExtentIndexSize> encode_extent_index(
    const ExtentIndex& index) {
    ext4_extent_idx disk{};
    if (!to_disk_extent_index(index, disk)) {
        throw std::invalid_argument("extent index physical block exceeds 48 bits");
    }
    std::array<std::uint8_t, kExtentIndexSize> out{};
    detail::store_le32(out.data(), disk.ei_block);
    detail::store_le16(out.data() + 4U, disk.ei_leaf_lo);
    detail::store_le16(out.data() + 6U, disk.ei_leaf_hi);
    detail::store_le16(out.data() + 8U, disk.ei_unused);
    return out;
}

inline std::array<std::uint8_t, kExtentIndexSize> encode_extent_idx(
    const ExtentIndex& index) {
    return encode_extent_index(index);
}

inline bool decode_extent_index(const std::uint8_t* raw,
                                std::size_t size,
                                ExtentIndex& index) noexcept {
    if (raw == nullptr || size < kExtentIndexSize) {
        return false;
    }
    ext4_extent_idx disk{};
    disk.ei_block = detail::load_le32(raw);
    disk.ei_leaf_lo = detail::load_le16(raw + 4U);
    disk.ei_leaf_hi = detail::load_le16(raw + 6U);
    disk.ei_unused = detail::load_le16(raw + 8U);
    return from_disk_extent_index(disk, index);
}

inline bool decode_extent_idx(const std::uint8_t* raw,
                              std::size_t size,
                              ExtentIndex& index) noexcept {
    return decode_extent_index(raw, size, index);
}

inline bool to_disk_extent(const Extent& extent, ext4_extent& disk) noexcept {
    if (!valid_extent_length(extent) ||
        !detail::physical_range_fits(extent.physical_block, extent.length)) {
        return false;
    }
    const std::uint32_t encoded_length =
        extent.length + (extent.unwritten ? kInitializedMaxLength : 0U);
    if (encoded_length > std::numeric_limits<std::uint16_t>::max()) {
        return false;
    }
    disk.ee_block = extent.logical_block;
    disk.ee_len = static_cast<std::uint16_t>(encoded_length);
    disk.ee_start_hi =
        static_cast<std::uint16_t>((extent.physical_block >> 32U) & 0xFFFFU);
    disk.ee_start_lo =
        static_cast<std::uint32_t>(extent.physical_block & 0xFFFFFFFFU);
    return true;
}

inline bool from_disk_extent(const ext4_extent& disk, Extent& extent) noexcept {
    if (disk.ee_len == 0U) {
        return false;
    }
    Extent decoded{};
    decoded.logical_block = disk.ee_block;
    decoded.physical_block =
        static_cast<std::uint64_t>(disk.ee_start_lo) |
        (static_cast<std::uint64_t>(disk.ee_start_hi) << 32U);
    if (disk.ee_len <= kInitializedMaxLength) {
        decoded.unwritten = false;
        decoded.length = disk.ee_len;
    } else {
        decoded.unwritten = true;
        decoded.length =
            static_cast<std::uint32_t>(disk.ee_len) - kInitializedMaxLength;
    }
    if (!valid_extent_length(decoded) ||
        !detail::physical_range_fits(decoded.physical_block, decoded.length)) {
        return false;
    }
    extent = decoded;
    return true;
}

inline std::array<std::uint8_t, kExtentSize> encode_extent(
    const Extent& extent) {
    ext4_extent disk{};
    if (!to_disk_extent(extent, disk)) {
        throw std::invalid_argument("invalid ext4 extent length or block range");
    }
    std::array<std::uint8_t, kExtentSize> out{};
    detail::store_le32(out.data(), disk.ee_block);
    detail::store_le16(out.data() + 4U, disk.ee_len);
    detail::store_le16(out.data() + 6U, disk.ee_start_hi);
    detail::store_le32(out.data() + 8U, disk.ee_start_lo);
    return out;
}

inline bool decode_extent(const std::uint8_t* raw,
                          std::size_t size,
                          Extent& extent) noexcept {
    if (raw == nullptr || size < kExtentSize) {
        return false;
    }
    ext4_extent disk{};
    disk.ee_block = detail::load_le32(raw);
    disk.ee_len = detail::load_le16(raw + 4U);
    disk.ee_start_hi = detail::load_le16(raw + 6U);
    disk.ee_start_lo = detail::load_le32(raw + 8U);
    return from_disk_extent(disk, extent);
}

class ExtentTree {
public:
    using AllocateBlock = std::function<std::uint64_t()>;
    using ReleaseBlock = std::function<void(std::uint64_t)>;
    using BlockReader =
        std::function<std::vector<std::uint8_t>(std::uint64_t)>;

    struct Config {
        std::uint32_t block_size{4096};
        AllocateBlock allocate_block;
        ReleaseBlock release_block;
    };

    struct NodeView {
        std::uint64_t block{0};
        std::uint16_t depth{0};
        std::uint16_t max{0};
        bool root{false};
        std::vector<Extent> extents;
        std::vector<ExtentIndex> indexes;
        std::vector<std::uint64_t> child_blocks;
    };

    struct PunchResult {
        Status status;
        std::vector<PhysicalRange> released;

        [[nodiscard]] std::uint64_t released_block_count() const noexcept {
            std::uint64_t total = 0;
            for (const PhysicalRange& range : released) {
                total += range.block_count;
            }
            return total;
        }
    };

    ExtentTree();
    explicit ExtentTree(Config config);
    ~ExtentTree();

    ExtentTree(const ExtentTree&) = delete;
    ExtentTree& operator=(const ExtentTree&) = delete;
    ExtentTree(ExtentTree&& other) noexcept;
    ExtentTree& operator=(ExtentTree&& other) noexcept;

    [[nodiscard]] std::uint32_t block_size() const noexcept {
        return config_.block_size;
    }

    [[nodiscard]] std::uint16_t external_max_entries() const noexcept {
        return external_max_;
    }

    [[nodiscard]] std::uint16_t depth() const noexcept;
    [[nodiscard]] std::uint64_t extent_count() const noexcept {
        return static_cast<std::uint64_t>(extents_.size());
    }

    [[nodiscard]] const std::vector<Extent>& all_extents() const noexcept {
        return extents_;
    }

    [[nodiscard]] std::optional<Extent> lookup(std::uint32_t logical_block) const;
    [[nodiscard]] std::vector<Extent> lookup_range(
        std::uint32_t logical_start, std::uint32_t length) const;
    [[nodiscard]] std::vector<Extent> query(std::uint32_t logical_start,
                                            std::uint32_t length) const {
        return lookup_range(logical_start, length);
    }

    Status preallocate(std::uint32_t logical_start,
                       std::uint32_t length,
                       std::uint64_t physical_start);
    Status insert_unwritten(std::uint32_t logical_start,
                            std::uint32_t length,
                            std::uint64_t physical_start) {
        return preallocate(logical_start, length, physical_start);
    }

    Status initialize(std::uint32_t logical_start,
                      std::uint32_t length,
                      std::uint64_t* converted_blocks = nullptr);
    Status write(std::uint32_t logical_start,
                 std::uint32_t length,
                 std::uint64_t* converted_blocks = nullptr) {
        return initialize(logical_start, length, converted_blocks);
    }

    [[nodiscard]] PunchResult punch_hole(std::uint32_t logical_start,
                                         std::uint32_t length);

    [[nodiscard]] ext4_extent_header root_header() const noexcept;
    [[nodiscard]] std::array<std::uint8_t, kInodeBlockSize> inode_block() const;
    [[nodiscard]] std::vector<BlockImage> external_blocks() const;
    [[nodiscard]] std::vector<NodeView> snapshot_nodes() const;

    Status load_inode_block(
        const std::array<std::uint8_t, kInodeBlockSize>& inode,
        const BlockReader& reader);
    Status load_inode_block(const std::uint8_t* raw,
                            std::size_t size,
                            const BlockReader& reader);

    [[nodiscard]] Status validate(std::string* error = nullptr) const;

private:
    struct Node {
        std::uint64_t block{0};
        std::uint16_t depth{0};
        std::uint16_t max{0};
        bool root{false};
        bool external{false};
        std::vector<Extent> extents;
        std::vector<ExtentIndex> indexes;
        std::vector<std::size_t> children;
    };

    Config config_;
    std::uint16_t external_max_{0};
    std::uint32_t generation_{0};
    std::uint64_t next_synthetic_block_{1};
    std::vector<Node> nodes_;
    std::size_t root_index_{0};
    std::vector<Extent> extents_;

    static std::uint32_t extent_max_length(bool unwritten) noexcept {
        return unwritten ? kUnwrittenMaxLength : kInitializedMaxLength;
    }

    [[nodiscard]] std::uint16_t expected_max(bool root) const noexcept {
        return root ? kRootMaxEntries : external_max_;
    }

    [[nodiscard]] Status canonicalize(std::vector<Extent>& extents) const;
    Status rebuild_tree();
    Status build_layout(std::vector<Node>& built,
                        std::vector<std::uint64_t>& allocated_blocks,
                        std::size_t& root_index);
    Status allocate_external_node(Node& node,
                                  std::vector<std::uint64_t>& allocated_blocks);
    void release_nodes(std::vector<Node>& nodes) noexcept;
    void release_allocated_blocks(
        const std::vector<std::uint64_t>& blocks) noexcept;
    void release_all_nodes() noexcept;
    Status commit_extents(std::vector<Extent> candidate);

    [[nodiscard]] std::uint32_t first_key(const Node& node) const noexcept;
    [[nodiscard]] Status validate_node(
        std::size_t index,
        std::uint16_t expected_depth,
        std::vector<Extent>& flattened,
        std::vector<std::uint64_t>& seen_blocks) const;
    Status parse_node(const std::uint8_t* raw,
                      std::size_t size,
                      std::uint64_t block,
                      bool root,
                      std::uint16_t expected_depth,
                      const BlockReader& reader,
                      std::vector<Node>& nodes,
                      std::vector<std::uint64_t>& seen_blocks,
                      std::vector<Extent>& flattened,
                      std::size_t& node_index);

    static std::vector<std::size_t> balanced_partition(std::size_t total,
                                                       std::size_t capacity,
                                                       std::size_t min_groups);
};

inline ExtentTree::ExtentTree() : ExtentTree(Config{}) {}

inline ExtentTree::ExtentTree(Config config) : config_(std::move(config)) {
    if (config_.block_size < kInodeBlockSize) {
        throw std::invalid_argument(
            "ext4 extent tree block_size must be at least 60 bytes");
    }
    const std::uint64_t raw_max =
        (static_cast<std::uint64_t>(config_.block_size) - kExtentHeaderSize) /
        kExtentSize;
    const std::uint64_t capped_max =
        std::min<std::uint64_t>(raw_max, std::numeric_limits<std::uint16_t>::max());
    external_max_ = static_cast<std::uint16_t>(capped_max);
    if (external_max_ < kRootMaxEntries) {
        throw std::invalid_argument(
            "ext4 extent tree block_size leaves fewer than four entries");
    }

    Node root;
    root.depth = 0;
    root.max = kRootMaxEntries;
    root.root = true;
    nodes_.push_back(std::move(root));
    root_index_ = 0;
}

inline ExtentTree::~ExtentTree() {
    release_all_nodes();
}

inline ExtentTree::ExtentTree(ExtentTree&& other) noexcept
    : config_(std::move(other.config_)),
      external_max_(other.external_max_),
      generation_(other.generation_),
      next_synthetic_block_(other.next_synthetic_block_),
      nodes_(std::move(other.nodes_)),
      root_index_(other.root_index_),
      extents_(std::move(other.extents_)) {
    other.nodes_.clear();
    other.extents_.clear();
    other.root_index_ = 0;
}

inline ExtentTree& ExtentTree::operator=(ExtentTree&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    release_all_nodes();
    config_ = std::move(other.config_);
    external_max_ = other.external_max_;
    generation_ = other.generation_;
    next_synthetic_block_ = other.next_synthetic_block_;
    nodes_ = std::move(other.nodes_);
    root_index_ = other.root_index_;
    extents_ = std::move(other.extents_);
    other.nodes_.clear();
    other.extents_.clear();
    other.root_index_ = 0;
    return *this;
}

inline std::uint16_t ExtentTree::depth() const noexcept {
    if (nodes_.empty() || root_index_ >= nodes_.size()) {
        return 0;
    }
    return nodes_[root_index_].depth;
}

inline std::uint32_t ExtentTree::first_key(const Node& node) const noexcept {
    if (node.depth == 0U) {
        return node.extents.empty() ? 0U : node.extents.front().logical_block;
    }
    return node.indexes.empty() ? 0U : node.indexes.front().logical_block;
}

inline std::optional<Extent> ExtentTree::lookup(
    std::uint32_t logical_block) const {
    if (nodes_.empty() || root_index_ >= nodes_.size()) {
        return std::nullopt;
    }

    std::size_t current = root_index_;
    while (nodes_[current].depth > 0U) {
        const Node& node = nodes_[current];
        const auto upper = std::upper_bound(
            node.indexes.begin(), node.indexes.end(), logical_block,
            [](std::uint32_t value, const ExtentIndex& index) {
                return value < index.logical_block;
            });
        if (upper == node.indexes.begin()) {
            return std::nullopt;
        }
        const std::size_t position =
            static_cast<std::size_t>((upper - node.indexes.begin()) - 1);
        if (position >= node.children.size()) {
            return std::nullopt;
        }
        current = node.children[position];
        if (current >= nodes_.size()) {
            return std::nullopt;
        }
    }

    const Node& leaf = nodes_[current];
    const auto upper = std::upper_bound(
        leaf.extents.begin(), leaf.extents.end(), logical_block,
        [](std::uint32_t value, const Extent& extent) {
            return value < extent.logical_block;
        });
    if (upper == leaf.extents.begin()) {
        return std::nullopt;
    }
    const Extent& candidate = *(upper - 1);
    if (static_cast<std::uint64_t>(logical_block) >= candidate.logical_end()) {
        return std::nullopt;
    }
    return candidate;
}

inline std::vector<Extent> ExtentTree::lookup_range(
    std::uint32_t logical_start, std::uint32_t length) const {
    std::vector<Extent> result;
    if (length == 0U || !detail::logical_range_fits(logical_start, length)) {
        return result;
    }
    const std::uint64_t query_end =
        static_cast<std::uint64_t>(logical_start) + length;
    for (const Extent& extent : extents_) {
        if (extent.logical_end() <= logical_start ||
            static_cast<std::uint64_t>(extent.logical_block) >= query_end) {
            continue;
        }
        const std::uint64_t overlap_start =
            std::max<std::uint64_t>(extent.logical_block, logical_start);
        const std::uint64_t overlap_end =
            std::min<std::uint64_t>(extent.logical_end(), query_end);
        if (overlap_start >= overlap_end) {
            continue;
        }
        Extent clipped = extent;
        clipped.logical_block = static_cast<std::uint32_t>(overlap_start);
        clipped.physical_block =
            extent.physical_block + (overlap_start - extent.logical_block);
        clipped.length = static_cast<std::uint32_t>(overlap_end - overlap_start);
        result.push_back(clipped);
    }
    return result;
}

inline Status ExtentTree::canonicalize(std::vector<Extent>& extents) const {
    std::vector<Extent> split;
    split.reserve(extents.size());

    for (const Extent& extent : extents) {
        if (!valid_extent_length(extent) ||
            !detail::logical_range_fits(extent.logical_block, extent.length) ||
            !detail::physical_range_fits(extent.physical_block,
                                         extent.length)) {
            return Status::failure(StatusCode::invalid_argument,
                                   "extent length or block range is invalid");
        }

        const std::uint32_t limit = extent_max_length(extent.unwritten);
        std::uint64_t logical = extent.logical_block;
        std::uint64_t physical = extent.physical_block;
        std::uint32_t remaining = extent.length;
        while (remaining > 0U) {
            const std::uint32_t chunk = std::min(remaining, limit);
            Extent piece;
            piece.logical_block = static_cast<std::uint32_t>(logical);
            piece.physical_block = physical;
            piece.length = chunk;
            piece.unwritten = extent.unwritten;
            split.push_back(piece);
            logical += chunk;
            physical += chunk;
            remaining -= chunk;
        }
    }

    std::sort(split.begin(), split.end(),
              [](const Extent& lhs, const Extent& rhs) {
                  return lhs.logical_block < rhs.logical_block;
              });

    for (std::size_t index = 1; index < split.size(); ++index) {
        if (split[index - 1].logical_end() > split[index].logical_block) {
            return Status::failure(StatusCode::overlap,
                                   "logical extent ranges overlap");
        }
    }

    std::vector<Extent> merged;
    merged.reserve(split.size());
    for (const Extent& extent : split) {
        if (!merged.empty()) {
            Extent& previous = merged.back();
            const std::uint64_t combined_length =
                static_cast<std::uint64_t>(previous.length) + extent.length;
            if (previous.unwritten == extent.unwritten &&
                previous.logical_end() == extent.logical_block &&
                previous.physical_end() == extent.physical_block &&
                combined_length <= extent_max_length(previous.unwritten)) {
                previous.length = static_cast<std::uint32_t>(combined_length);
                continue;
            }
        }
        merged.push_back(extent);
    }

    extents = std::move(merged);
    return Status::success();
}

inline Status ExtentTree::commit_extents(std::vector<Extent> candidate) {
    Status status = canonicalize(candidate);
    if (!status.ok()) {
        return status;
    }
    if (candidate == extents_) {
        return Status::success();
    }

    std::vector<Extent> previous = std::move(extents_);
    extents_ = std::move(candidate);
    status = rebuild_tree();
    if (!status.ok()) {
        extents_ = std::move(previous);
        return status;
    }
    ++generation_;
    return status;
}

inline std::vector<std::size_t> ExtentTree::balanced_partition(
    std::size_t total, std::size_t capacity, std::size_t min_groups) {
    if (total == 0U || capacity == 0U) {
        return {};
    }
    std::size_t groups = (total + capacity - 1U) / capacity;
    groups = std::max(groups, min_groups);
    groups = std::min(groups, total);
    if (groups == 0U) {
        return {};
    }

    const std::size_t base = total / groups;
    const std::size_t extra = total % groups;
    std::vector<std::size_t> sizes(groups, base);
    for (std::size_t index = 0; index < extra; ++index) {
        ++sizes[index];
    }
    return sizes;
}

inline Status ExtentTree::allocate_external_node(
    Node& node, std::vector<std::uint64_t>& allocated_blocks) {
    std::uint64_t block = 0;
    try {
        if (config_.allocate_block) {
            block = config_.allocate_block();
        } else {
            block = next_synthetic_block_++;
        }
    } catch (const std::exception& error) {
        return Status::failure(StatusCode::no_space,
                               std::string("metadata allocation failed: ") +
                                   error.what());
    } catch (...) {
        return Status::failure(StatusCode::no_space,
                               "metadata allocation failed");
    }

    if (block > kMaxPhysicalBlock) {
        return Status::failure(StatusCode::no_space,
                               "metadata block number exceeds 48 bits");
    }
    if (std::find(allocated_blocks.begin(), allocated_blocks.end(), block) !=
        allocated_blocks.end()) {
        return Status::failure(StatusCode::no_space,
                               "metadata allocator returned a duplicate block");
    }

    node.block = block;
    node.external = true;
    allocated_blocks.push_back(block);
    return Status::success();
}

inline Status ExtentTree::build_layout(
    std::vector<Node>& built,
    std::vector<std::uint64_t>& allocated_blocks,
    std::size_t& root_index) {
    built.clear();
    allocated_blocks.clear();

    if (extents_.size() <= static_cast<std::size_t>(kRootMaxEntries)) {
        Node root;
        root.depth = 0;
        root.max = kRootMaxEntries;
        root.root = true;
        root.extents = extents_;
        built.push_back(std::move(root));
        root_index = 0;
        return Status::success();
    }

    std::vector<std::size_t> level;
    const std::vector<std::size_t> leaf_sizes =
        balanced_partition(extents_.size(), external_max_, 2U);
    std::size_t offset = 0;
    for (const std::size_t count : leaf_sizes) {
        Node leaf;
        leaf.depth = 0;
        leaf.max = external_max_;
        leaf.extents.assign(extents_.begin() + static_cast<std::ptrdiff_t>(offset),
                            extents_.begin() +
                                static_cast<std::ptrdiff_t>(offset + count));
        offset += count;
        Status status = allocate_external_node(leaf, allocated_blocks);
        if (!status.ok()) {
            return status;
        }
        const std::size_t index = built.size();
        built.push_back(std::move(leaf));
        level.push_back(index);
    }

    std::uint16_t child_depth = 0;
    while (level.size() > static_cast<std::size_t>(kRootMaxEntries)) {
        const std::vector<std::size_t> group_sizes =
            balanced_partition(level.size(), external_max_, 2U);
        std::vector<std::size_t> parents;
        std::size_t child_offset = 0;
        for (const std::size_t count : group_sizes) {
            Node parent;
            parent.depth = static_cast<std::uint16_t>(child_depth + 1U);
            parent.max = external_max_;
            for (std::size_t child = 0; child < count; ++child) {
                const std::size_t child_index = level[child_offset + child];
                ExtentIndex index;
                index.logical_block = first_key(built[child_index]);
                index.leaf_block = built[child_index].block;
                parent.indexes.push_back(index);
                parent.children.push_back(child_index);
            }
            child_offset += count;
            Status status = allocate_external_node(parent, allocated_blocks);
            if (!status.ok()) {
                return status;
            }
            const std::size_t index = built.size();
            built.push_back(std::move(parent));
            parents.push_back(index);
        }
        level = std::move(parents);
        ++child_depth;
    }

    Node root;
    root.depth = static_cast<std::uint16_t>(child_depth + 1U);
    root.max = kRootMaxEntries;
    root.root = true;
    for (const std::size_t child_index : level) {
        ExtentIndex index;
        index.logical_block = first_key(built[child_index]);
        index.leaf_block = built[child_index].block;
        root.indexes.push_back(index);
        root.children.push_back(child_index);
    }
    const std::size_t new_root = built.size();
    built.push_back(std::move(root));
    root_index = new_root;
    return Status::success();
}

inline Status ExtentTree::rebuild_tree() {
    std::vector<Node> built;
    std::vector<std::uint64_t> allocated_blocks;
    std::size_t new_root = 0;
    Status status = build_layout(built, allocated_blocks, new_root);
    if (!status.ok()) {
        release_allocated_blocks(allocated_blocks);
        return status;
    }

    release_all_nodes();
    nodes_ = std::move(built);
    root_index_ = new_root;
    return Status::success();
}

inline void ExtentTree::release_allocated_blocks(
    const std::vector<std::uint64_t>& blocks) noexcept {
    if (!config_.release_block) {
        return;
    }
    for (const std::uint64_t block : blocks) {
        try {
            config_.release_block(block);
        } catch (...) {
        }
    }
}

inline void ExtentTree::release_nodes(std::vector<Node>& nodes) noexcept {
    if (!config_.release_block) {
        return;
    }
    for (const Node& node : nodes) {
        if (!node.external) {
            continue;
        }
        try {
            config_.release_block(node.block);
        } catch (...) {
        }
    }
}

inline void ExtentTree::release_all_nodes() noexcept {
    release_nodes(nodes_);
    nodes_.clear();
}

inline Status ExtentTree::preallocate(std::uint32_t logical_start,
                                      std::uint32_t length,
                                      std::uint64_t physical_start) {
    if (length == 0U) {
        return Status::failure(StatusCode::invalid_argument,
                               "preallocation length must be nonzero");
    }
    if (!detail::logical_range_fits(logical_start, length)) {
        return Status::failure(StatusCode::invalid_argument,
                               "logical range exceeds the 32-bit block space");
    }
    if (!detail::physical_range_fits(physical_start, length)) {
        return Status::failure(StatusCode::invalid_argument,
                               "physical range exceeds the 48-bit block space");
    }

    const std::uint64_t logical_end =
        static_cast<std::uint64_t>(logical_start) + length;
    for (const Extent& extent : extents_) {
        if (extent.logical_end() > logical_start &&
            static_cast<std::uint64_t>(extent.logical_block) < logical_end) {
            return Status::failure(StatusCode::overlap,
                                   "preallocation overlaps an existing extent");
        }
    }

    std::vector<Extent> candidate = extents_;
    std::uint64_t logical = logical_start;
    std::uint64_t physical = physical_start;
    std::uint32_t remaining = length;
    while (remaining > 0U) {
        const std::uint32_t chunk = std::min(remaining, kUnwrittenMaxLength);
        Extent extent;
        extent.logical_block = static_cast<std::uint32_t>(logical);
        extent.physical_block = physical;
        extent.length = chunk;
        extent.unwritten = true;
        candidate.push_back(extent);
        logical += chunk;
        physical += chunk;
        remaining -= chunk;
    }
    return commit_extents(std::move(candidate));
}

inline Status ExtentTree::initialize(std::uint32_t logical_start,
                                     std::uint32_t length,
                                     std::uint64_t* converted_blocks) {
    if (converted_blocks != nullptr) {
        *converted_blocks = 0;
    }
    if (length == 0U) {
        return Status::failure(StatusCode::invalid_argument,
                               "initialization length must be nonzero");
    }
    if (!detail::logical_range_fits(logical_start, length)) {
        return Status::failure(StatusCode::invalid_argument,
                               "logical range exceeds the 32-bit block space");
    }

    const std::uint64_t target_start = logical_start;
    const std::uint64_t target_end =
        static_cast<std::uint64_t>(logical_start) + length;
    std::vector<Extent> candidate;
    candidate.reserve(extents_.size() + 2U);
    std::uint64_t converted = 0;

    for (const Extent& extent : extents_) {
        const std::uint64_t overlap_start =
            std::max<std::uint64_t>(extent.logical_block, target_start);
        const std::uint64_t overlap_end =
            std::min<std::uint64_t>(extent.logical_end(), target_end);

        if (overlap_start >= overlap_end) {
            candidate.push_back(extent);
            continue;
        }

        if (extent.logical_block < overlap_start) {
            Extent left = extent;
            left.length =
                static_cast<std::uint32_t>(overlap_start - extent.logical_block);
            candidate.push_back(left);
        }

        Extent initialized;
        initialized.logical_block = static_cast<std::uint32_t>(overlap_start);
        initialized.physical_block =
            extent.physical_block +
            (overlap_start -
             static_cast<std::uint64_t>(extent.logical_block));
        initialized.length =
            static_cast<std::uint32_t>(overlap_end - overlap_start);
        initialized.unwritten = false;
        candidate.push_back(initialized);
        if (extent.unwritten) {
            converted += initialized.length;
        }

        if (overlap_end < extent.logical_end()) {
            Extent right = extent;
            right.logical_block = static_cast<std::uint32_t>(overlap_end);
            right.physical_block =
                extent.physical_block +
                (overlap_end -
                 static_cast<std::uint64_t>(extent.logical_block));
            right.length =
                static_cast<std::uint32_t>(extent.logical_end() - overlap_end);
            candidate.push_back(right);
        }
    }

    Status status = commit_extents(std::move(candidate));
    if (status.ok() && converted_blocks != nullptr) {
        *converted_blocks = converted;
    }
    return status;
}

inline ExtentTree::PunchResult ExtentTree::punch_hole(
    std::uint32_t logical_start, std::uint32_t length) {
    PunchResult result;
    if (length == 0U) {
        result.status =
            Status::failure(StatusCode::invalid_argument,
                            "punch length must be nonzero");
        return result;
    }
    if (!detail::logical_range_fits(logical_start, length)) {
        result.status =
            Status::failure(StatusCode::invalid_argument,
                            "logical range exceeds the 32-bit block space");
        return result;
    }

    const std::uint64_t hole_start = logical_start;
    const std::uint64_t hole_end =
        static_cast<std::uint64_t>(logical_start) + length;
    std::vector<Extent> candidate;
    candidate.reserve(extents_.size() + 2U);
    std::vector<PhysicalRange> released;

    for (const Extent& extent : extents_) {
        const std::uint64_t overlap_start =
            std::max<std::uint64_t>(extent.logical_block, hole_start);
        const std::uint64_t overlap_end =
            std::min<std::uint64_t>(extent.logical_end(), hole_end);

        if (overlap_start >= overlap_end) {
            candidate.push_back(extent);
            continue;
        }

        if (extent.logical_block < overlap_start) {
            Extent left = extent;
            left.length =
                static_cast<std::uint32_t>(overlap_start - extent.logical_block);
            candidate.push_back(left);
        }

        PhysicalRange range;
        range.physical_block =
            extent.physical_block +
            (overlap_start -
             static_cast<std::uint64_t>(extent.logical_block));
        range.block_count =
            static_cast<std::uint32_t>(overlap_end - overlap_start);
        released.push_back(range);

        if (overlap_end < extent.logical_end()) {
            Extent right = extent;
            right.logical_block = static_cast<std::uint32_t>(overlap_end);
            right.physical_block =
                extent.physical_block +
                (overlap_end -
                 static_cast<std::uint64_t>(extent.logical_block));
            right.length =
                static_cast<std::uint32_t>(extent.logical_end() - overlap_end);
            candidate.push_back(right);
        }
    }

    result.status = commit_extents(std::move(candidate));
    if (result.status.ok()) {
        result.released = std::move(released);
    }
    return result;
}

inline ext4_extent_header ExtentTree::root_header() const noexcept {
    ext4_extent_header header;
    header.eh_magic = kExtentMagic;
    header.eh_max = kRootMaxEntries;
    header.eh_depth = depth();
    header.eh_generation = generation_;
    if (!nodes_.empty() && root_index_ < nodes_.size()) {
        const Node& root = nodes_[root_index_];
        header.eh_entries = static_cast<std::uint16_t>(
            root.depth == 0U ? root.extents.size() : root.indexes.size());
    }
    return header;
}

inline std::array<std::uint8_t, kInodeBlockSize> ExtentTree::inode_block()
    const {
    std::array<std::uint8_t, kInodeBlockSize> out{};
    if (nodes_.empty() || root_index_ >= nodes_.size()) {
        return out;
    }
    const Node& root = nodes_[root_index_];
    const ext4_extent_header header = root_header();
    const auto encoded_header = encode_extent_header(header);
    std::copy(encoded_header.begin(), encoded_header.end(), out.begin());

    std::size_t offset = kExtentHeaderSize;
    if (root.depth == 0U) {
        for (const Extent& extent : root.extents) {
            const auto encoded = encode_extent(extent);
            std::copy(encoded.begin(), encoded.end(),
                      out.begin() + static_cast<std::ptrdiff_t>(offset));
            offset += kExtentSize;
        }
    } else {
        for (const ExtentIndex& index : root.indexes) {
            const auto encoded = encode_extent_index(index);
            std::copy(encoded.begin(), encoded.end(),
                      out.begin() + static_cast<std::ptrdiff_t>(offset));
            offset += kExtentIndexSize;
        }
    }
    return out;
}

inline std::vector<BlockImage> ExtentTree::external_blocks() const {
    std::vector<BlockImage> result;
    for (const Node& node : nodes_) {
        if (!node.external) {
            continue;
        }
        BlockImage image;
        image.block = node.block;
        image.data.assign(config_.block_size, 0U);

        ext4_extent_header header;
        header.eh_magic = kExtentMagic;
        header.eh_entries =
            static_cast<std::uint16_t>(node.depth == 0U ? node.extents.size()
                                                        : node.indexes.size());
        header.eh_max = node.max;
        header.eh_depth = node.depth;
        header.eh_generation = generation_;
        const auto encoded_header = encode_extent_header(header);
        std::copy(encoded_header.begin(), encoded_header.end(),
                  image.data.begin());

        std::size_t offset = kExtentHeaderSize;
        if (node.depth == 0U) {
            for (const Extent& extent : node.extents) {
                const auto encoded = encode_extent(extent);
                std::copy(encoded.begin(), encoded.end(),
                          image.data.begin() +
                              static_cast<std::ptrdiff_t>(offset));
                offset += kExtentSize;
            }
        } else {
            for (const ExtentIndex& index : node.indexes) {
                const auto encoded = encode_extent_index(index);
                std::copy(encoded.begin(), encoded.end(),
                          image.data.begin() +
                              static_cast<std::ptrdiff_t>(offset));
                offset += kExtentIndexSize;
            }
        }
        result.push_back(std::move(image));
    }
    return result;
}

inline std::vector<ExtentTree::NodeView> ExtentTree::snapshot_nodes() const {
    std::vector<NodeView> result;
    result.reserve(nodes_.size());
    for (const Node& node : nodes_) {
        NodeView view;
        view.block = node.block;
        view.depth = node.depth;
        view.max = node.max;
        view.root = node.root;
        view.extents = node.extents;
        view.indexes = node.indexes;
        for (const std::size_t child : node.children) {
            if (child < nodes_.size()) {
                view.child_blocks.push_back(nodes_[child].block);
            }
        }
        result.push_back(std::move(view));
    }
    return result;
}

inline Status ExtentTree::validate_node(
    std::size_t index,
    std::uint16_t expected_depth,
    std::vector<Extent>& flattened,
    std::vector<std::uint64_t>& seen_blocks) const {
    if (index >= nodes_.size()) {
        return Status::failure(StatusCode::corrupt,
                               "tree child index is out of range");
    }
    const Node& node = nodes_[index];
    const bool is_root = index == root_index_;
    if (node.root != is_root) {
        return Status::failure(StatusCode::corrupt,
                               "root marker does not match tree topology");
    }
    if (node.depth != expected_depth) {
        return Status::failure(StatusCode::corrupt,
                               "inconsistent node depth");
    }
    if (node.max != expected_max(is_root)) {
        return Status::failure(StatusCode::corrupt,
                               "node max does not match root/block capacity");
    }
    if (is_root && node.external) {
        return Status::failure(StatusCode::corrupt,
                               "root must remain inside the inode i_block");
    }
    if (!is_root && !node.external) {
        return Status::failure(StatusCode::corrupt,
                               "non-root node must use an external block");
    }
    if (!is_root) {
        if (node.block > kMaxPhysicalBlock) {
            return Status::failure(StatusCode::corrupt,
                                   "metadata block exceeds 48 bits");
        }
        if (std::find(seen_blocks.begin(), seen_blocks.end(), node.block) !=
            seen_blocks.end()) {
            return Status::failure(StatusCode::corrupt,
                                   "metadata block is referenced twice");
        }
        seen_blocks.push_back(node.block);
        if (node.depth == 0U && node.extents.empty()) {
            return Status::failure(StatusCode::corrupt,
                                   "empty external node was not reclaimed");
        }
        if (node.depth > 0U && node.indexes.empty()) {
            return Status::failure(StatusCode::corrupt,
                                   "empty external index node was not reclaimed");
        }
    }

    const std::size_t entry_count =
        node.depth == 0U ? node.extents.size() : node.indexes.size();
    if (entry_count > static_cast<std::size_t>(node.max)) {
        return Status::failure(StatusCode::corrupt,
                               "node entry count exceeds max");
    }
    if (node.depth == 0U && !node.indexes.empty()) {
        return Status::failure(StatusCode::corrupt,
                               "leaf node contains index entries");
    }
    if (node.depth > 0U &&
        (node.indexes.size() != node.children.size() ||
         !node.extents.empty())) {
        return Status::failure(StatusCode::corrupt,
                               "index node child arrays are inconsistent");
    }

    if (node.depth == 0U) {
        for (std::size_t item = 0; item < node.extents.size(); ++item) {
            const Extent& extent = node.extents[item];
            if (!valid_extent_length(extent) ||
                !detail::logical_range_fits(extent.logical_block,
                                            extent.length) ||
                !detail::physical_range_fits(extent.physical_block,
                                             extent.length)) {
                return Status::failure(StatusCode::corrupt,
                                       "leaf extent is not representable");
            }
            if (item > 0U &&
                node.extents[item - 1].logical_end() >
                    extent.logical_block) {
                return Status::failure(StatusCode::corrupt,
                                       "leaf extents overlap or are unsorted");
            }
            flattened.push_back(extent);
        }
        return Status::success();
    }

    for (std::size_t item = 0; item < node.indexes.size(); ++item) {
        const ExtentIndex& extent_index = node.indexes[item];
        if (extent_index.leaf_block > kMaxPhysicalBlock) {
            return Status::failure(StatusCode::corrupt,
                                   "child block exceeds 48 bits");
        }
        if (item > 0U &&
            node.indexes[item - 1].logical_block >=
                extent_index.logical_block) {
            return Status::failure(StatusCode::corrupt,
                                   "index keys are not strictly increasing");
        }
        Status status = validate_node(node.children[item],
                                      static_cast<std::uint16_t>(
                                          expected_depth - 1U),
                                      flattened, seen_blocks);
        if (!status.ok()) {
            return status;
        }
        const Node& child = nodes_[node.children[item]];
        if (first_key(child) != extent_index.logical_block) {
            return Status::failure(StatusCode::corrupt,
                                   "index key does not match child first key");
        }
    }
    return Status::success();
}

inline Status ExtentTree::validate(std::string* error) const {
    auto fail = [error](StatusCode code, const std::string& message) {
        if (error != nullptr) {
            *error = message;
        }
        return Status::failure(code, message);
    };

    if (nodes_.empty() || root_index_ >= nodes_.size()) {
        return fail(StatusCode::corrupt, "tree has no root node");
    }
    if (!nodes_[root_index_].root) {
        return fail(StatusCode::corrupt, "root node is not marked as root");
    }

    std::vector<Extent> flattened;
    std::vector<std::uint64_t> seen_blocks;
    Status status = validate_node(root_index_, nodes_[root_index_].depth,
                                  flattened, seen_blocks);
    if (!status.ok()) {
        return fail(status.code, status.message);
    }
    if (flattened != extents_) {
        return fail(StatusCode::corrupt,
                    "flattened tree differs from canonical extents");
    }
    for (std::size_t index = 1; index < flattened.size(); ++index) {
        if (flattened[index - 1].logical_end() >
            flattened[index].logical_block) {
            return fail(StatusCode::corrupt,
                        "tree extents overlap across nodes");
        }
    }
    if (error != nullptr) {
        error->clear();
    }
    return Status::success();
}

inline Status ExtentTree::parse_node(
    const std::uint8_t* raw,
    std::size_t size,
    std::uint64_t block,
    bool root,
    std::uint16_t expected_depth,
    const BlockReader& reader,
    std::vector<Node>& nodes,
    std::vector<std::uint64_t>& seen_blocks,
    std::vector<Extent>& flattened,
    std::size_t& node_index) {
    ext4_extent_header header{};
    if (!decode_extent_header(raw, size, header)) {
        return Status::failure(StatusCode::corrupt,
                               "invalid ext4 extent header magic or size");
    }
    if (header.eh_depth != expected_depth) {
        return Status::failure(StatusCode::corrupt,
                               "extent tree depth mismatch");
    }
    const std::uint16_t max_entries = expected_max(root);
    if (header.eh_max != max_entries) {
        return Status::failure(
            StatusCode::corrupt,
            "extent header max does not match inode/block capacity");
    }
    if (header.eh_entries > header.eh_max) {
        return Status::failure(StatusCode::corrupt,
                               "extent header entries exceed max");
    }
    if (size < kExtentHeaderSize +
                   static_cast<std::size_t>(header.eh_entries) *
                       (header.eh_depth == 0U ? kExtentSize : kExtentIndexSize)) {
        return Status::failure(StatusCode::corrupt,
                               "extent node payload is truncated");
    }

    Node node;
    node.block = block;
    node.depth = header.eh_depth;
    node.max = header.eh_max;
    node.root = root;
    node.external = !root;
    node_index = nodes.size();
    nodes.push_back(std::move(node));

    std::size_t offset = kExtentHeaderSize;
    if (header.eh_depth == 0U) {
        for (std::uint16_t item = 0; item < header.eh_entries; ++item) {
            Extent extent;
            if (!decode_extent(raw + offset, size - offset, extent)) {
                return Status::failure(StatusCode::corrupt,
                                       "invalid leaf extent encoding");
            }
            if (!nodes[node_index].extents.empty() &&
                nodes[node_index].extents.back().logical_end() >
                    extent.logical_block) {
                return Status::failure(StatusCode::corrupt,
                                       "leaf extents overlap or are unsorted");
            }
            nodes[node_index].extents.push_back(extent);
            flattened.push_back(extent);
            offset += kExtentSize;
        }
        return Status::success();
    }

    for (std::uint16_t item = 0; item < header.eh_entries; ++item) {
        ExtentIndex extent_index;
        if (!decode_extent_index(raw + offset, size - offset, extent_index)) {
            return Status::failure(StatusCode::corrupt,
                                   "invalid index entry encoding");
        }
        if (!nodes[node_index].indexes.empty() &&
            nodes[node_index].indexes.back().logical_block >=
                extent_index.logical_block) {
            return Status::failure(StatusCode::corrupt,
                                   "index keys are not strictly increasing");
        }
        if (std::find(seen_blocks.begin(), seen_blocks.end(),
                      extent_index.leaf_block) != seen_blocks.end()) {
            return Status::failure(StatusCode::corrupt,
                                   "metadata block is referenced twice");
        }
        seen_blocks.push_back(extent_index.leaf_block);
        offset += kExtentIndexSize;

        if (!reader) {
            return Status::failure(StatusCode::io_error,
                                   "external extent blocks require a reader");
        }

        std::vector<std::uint8_t> child_raw;
        try {
            child_raw = reader(extent_index.leaf_block);
        } catch (const std::exception& error) {
            return Status::failure(StatusCode::io_error,
                                   std::string("block read failed: ") +
                                       error.what());
        } catch (...) {
            return Status::failure(StatusCode::io_error,
                                   "block read failed");
        }
        if (child_raw.empty()) {
            return Status::failure(StatusCode::io_error,
                                   "block reader returned no data");
        }

        std::size_t child_index = 0;
        Status status = parse_node(
            child_raw.data(), child_raw.size(), extent_index.leaf_block,
            false, static_cast<std::uint16_t>(header.eh_depth - 1U), reader,
            nodes, seen_blocks, flattened, child_index);
        if (!status.ok()) {
            return status;
        }
        if (first_key(nodes[child_index]) != extent_index.logical_block) {
            return Status::failure(StatusCode::corrupt,
                                   "index key does not match child first key");
        }
        nodes[node_index].indexes.push_back(extent_index);
        nodes[node_index].children.push_back(child_index);
    }
    return Status::success();
}

inline Status ExtentTree::load_inode_block(
    const std::array<std::uint8_t, kInodeBlockSize>& inode,
    const BlockReader& reader) {
    return load_inode_block(inode.data(), inode.size(), reader);
}

inline Status ExtentTree::load_inode_block(const std::uint8_t* raw,
                                           std::size_t size,
                                           const BlockReader& reader) {
    if (raw == nullptr || size < kExtentHeaderSize) {
        return Status::failure(StatusCode::invalid_argument,
                               "inode i_block is truncated");
    }

    ext4_extent_header header{};
    if (!decode_extent_header(raw, size, header)) {
        return Status::failure(StatusCode::corrupt,
                               "invalid ext4 extent tree root");
    }
    if (header.eh_max != kRootMaxEntries) {
        return Status::failure(StatusCode::corrupt,
                               "root extent header max must be four");
    }

    std::vector<Node> loaded_nodes;
    std::vector<std::uint64_t> seen_blocks;
    std::vector<Extent> flattened;
    std::size_t root_index = 0;
    Status status =
        parse_node(raw, size, 0, true, header.eh_depth, reader, loaded_nodes,
                   seen_blocks, flattened, root_index);
    if (!status.ok()) {
        return status;
    }
    for (std::size_t index = 1; index < flattened.size(); ++index) {
        if (flattened[index - 1].logical_end() >
            flattened[index].logical_block) {
            return Status::failure(StatusCode::corrupt,
                                   "loaded tree extents overlap");
        }
    }

    std::uint64_t max_external = 0;
    for (const Node& node : loaded_nodes) {
        if (node.external) {
            max_external = std::max(max_external, node.block);
        }
    }
    if (!config_.allocate_block) {
        const std::uint64_t candidate = max_external + 1U;
        if (candidate > next_synthetic_block_) {
            next_synthetic_block_ = candidate;
        }
    }

    release_all_nodes();
    nodes_ = std::move(loaded_nodes);
    root_index_ = root_index;
    extents_ = std::move(flattened);
    generation_ = header.eh_generation;
    return Status::success();
}

}  // namespace ext4

#endif  // EXT4_EXTENT_TREE_HPP
