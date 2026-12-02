#include "reiserfs_audit.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace reiserfs {
namespace {

constexpr std::uint64_t kDiskBlockHeadSize = 24;
constexpr std::uint64_t kItemHeadSize = 24;
constexpr std::uint64_t kKeySize = 16;
constexpr std::uint64_t kDiskChildSize = 8;
constexpr std::uint64_t kOffsetMask = (1ULL << 60) - 1;
constexpr std::uint64_t kSuperblockMinimumSize = 76;
constexpr std::uint16_t kTypeIndirect = 1;

std::uint16_t load_le16(const std::uint8_t *p) {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t load_le32(const std::uint8_t *p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t load_le64(const std::uint8_t *p) {
    return static_cast<std::uint64_t>(load_le32(p)) |
           (static_cast<std::uint64_t>(load_le32(p + 4)) << 32);
}

bool checked_add(std::uint64_t a, std::uint64_t b, std::uint64_t &result) {
    if (a > std::numeric_limits<std::uint64_t>::max() - b) {
        return false;
    }
    result = a + b;
    return true;
}

bool checked_mul(std::uint64_t a, std::uint64_t b, std::uint64_t &result) {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) {
        return false;
    }
    result = a * b;
    return true;
}

struct Key {
    std::uint32_t dir_id = 0;
    std::uint32_t objectid = 0;
    std::uint64_t packed = 0;

    std::uint64_t offset() const { return packed & kOffsetMask; }
    std::uint8_t type() const {
        return static_cast<std::uint8_t>(packed >> 60);
    }
};

Key decode_key(const std::uint8_t *p) {
    Key key;
    key.dir_id = load_le32(p);
    key.objectid = load_le32(p + 4);
    key.packed = load_le64(p + 8);
    return key;
}

bool key_less(const Key &a, const Key &b) {
    if (a.dir_id != b.dir_id) {
        return a.dir_id < b.dir_id;
    }
    if (a.objectid != b.objectid) {
        return a.objectid < b.objectid;
    }
    return a.packed < b.packed;
}

std::string key_string(const Key &key) {
    std::ostringstream out;
    out << "dir=" << key.dir_id << ",obj=" << key.objectid
        << ",off=" << key.offset() << ",type=" << unsigned(key.type());
    return out.str();
}

struct KeyBounds {
    std::optional<Key> lower;
    std::optional<Key> upper;
};

bool key_out_of_bounds(const Key &key, const KeyBounds &bounds) {
    if (bounds.lower && key_less(key, *bounds.lower)) {
        return true;
    }
    if (bounds.upper && !key_less(key, *bounds.upper)) {
        return true;
    }
    return false;
}

struct Superblock {
    std::uint32_t block_count = 0;
    std::uint32_t free_blocks = 0;
    std::uint32_t root_block = 0;
    std::uint32_t journal_start = 0;
    std::uint32_t journal_blocks = 0;
    std::uint16_t block_size = 0;
    std::uint16_t tree_height = 0;
    std::uint16_t bmap_nr = 0;
    std::uint16_t version = 0;
    std::uint64_t superblock_block = 0;
    std::uint64_t bits_per_bitmap = 0;
};

struct BlockHead {
    std::uint16_t level = 0;
    std::uint16_t item_count = 0;
    std::uint16_t free_space = 0;
};

BlockHead decode_block_head(const std::uint8_t *p) {
    BlockHead head;
    head.level = load_le16(p);
    head.item_count = load_le16(p + 2);
    head.free_space = load_le16(p + 4);
    return head;
}

class MemoryImageReader final : public ImageReader {
public:
    MemoryImageReader(const void *data, std::size_t size)
        : data_(static_cast<const std::uint8_t *>(data)), size_(size) {}

    std::uint64_t size() const noexcept override {
        return static_cast<std::uint64_t>(size_);
    }

    bool read(std::uint64_t offset, void *destination,
              std::size_t length) const noexcept override {
        if (destination == nullptr) {
            return false;
        }
        if (offset > size_ || length > size_ - static_cast<std::size_t>(offset)) {
            return false;
        }
        std::memcpy(destination, data_ + static_cast<std::size_t>(offset),
                    length);
        return true;
    }

private:
    const std::uint8_t *data_;
    std::size_t size_;
};

class FileImageReader final : public ImageReader {
public:
    explicit FileImageReader(const std::string &path)
        : stream_(path, std::ios::binary), size_(0), open_(false) {
        if (!stream_.is_open()) {
            return;
        }
        stream_.seekg(0, std::ios::end);
        if (!stream_.good()) {
            return;
        }
        const std::streamoff end = stream_.tellg();
        if (end < 0) {
            return;
        }
        size_ = static_cast<std::uint64_t>(end);
        open_ = true;
    }

    bool is_open() const noexcept { return open_; }

    std::uint64_t size() const noexcept override { return size_; }

    bool read(std::uint64_t offset, void *destination,
              std::size_t length) const noexcept override {
        if (!open_ || destination == nullptr || offset > size_ ||
            length > size_ - offset) {
            return false;
        }
        stream_.clear();
        stream_.seekg(static_cast<std::streamoff>(offset));
        if (!stream_.good()) {
            return false;
        }
        stream_.read(static_cast<char *>(destination),
                     static_cast<std::streamsize>(length));
        return stream_.good() ||
               (stream_.eof() &&
                static_cast<std::size_t>(stream_.gcount()) == length);
    }

private:
    mutable std::ifstream stream_;
    std::uint64_t size_;
    bool open_;
};

class Auditor {
public:
    explicit Auditor(const AuditOptions &options)
        : options_(options), report_(), superblock_() {
        if (options_.max_diagnostics == 0) {
            options_.max_diagnostics = 1;
        }
    }

    AuditReport run(ImageReader &image) {
        image_ = &image;

        if (!parse_superblock()) {
            return std::move(report_);
        }
        validate_superblock();
        if (superblock_.block_count == 0 ||
            superblock_.bits_per_bitmap == 0) {
            return std::move(report_);
        }
        build_bitmap_store();
        validate_bitmap_identities();

        if (superblock_.root_block < superblock_.block_count) {
            audit_node(superblock_.root_block,
                       static_cast<std::uint16_t>(superblock_.tree_height),
                       KeyBounds{});
        }
        for (const auto &reference : block_references_) {
            if (visited_nodes_.count(reference.first) != 0) {
                add(DiagnosticCode::IndirectBlockIsMetadata,
                    "indirect pointer targets a formatted S+Tree node",
                    reference.first);
            }
        }

        return std::move(report_);
    }

private:
    struct PathGuard {
        std::vector<std::uint32_t> &path;
        std::set<std::uint32_t> &active;
        std::uint32_t block;

        ~PathGuard() {
            if (!path.empty()) {
                path.pop_back();
            }
            active.erase(block);
        }
    };

    struct BlockOwner {
        std::uint32_t dir_id = 0;
        std::uint32_t objectid = 0;
    };

    void add(DiagnosticCode code, std::string message,
             std::uint64_t block = UINT64_MAX,
             std::uint64_t offset = UINT64_MAX) {
        if (report_.diagnostics.size() >= options_.max_diagnostics) {
            return;
        }
        Diagnostic diagnostic;
        diagnostic.code = code;
        diagnostic.block = block;
        diagnostic.offset = offset;
        diagnostic.message = std::move(message);
        report_.diagnostics.push_back(std::move(diagnostic));
    }

    bool read_block(std::uint32_t block, std::vector<std::uint8_t> &buffer,
                    DiagnosticCode failure_code) {
        if (block >= superblock_.block_count) {
            add(failure_code, "block number exceeds s_block_count", block);
            return false;
        }
        std::uint64_t offset = 0;
        if (!checked_mul(block, superblock_.block_size, offset)) {
            add(failure_code, "block byte offset overflows", block);
            return false;
        }
        std::uint64_t end = 0;
        if (!checked_add(offset, superblock_.block_size, end) ||
            end > image_->size()) {
            add(failure_code, "block extends beyond the image", block, offset);
            return false;
        }
        buffer.assign(superblock_.block_size, 0);
        if (!image_->read(offset, buffer.data(), buffer.size())) {
            add(DiagnosticCode::IoError, "failed to read image block", block,
                offset);
            return false;
        }
        return true;
    }

    bool parse_superblock() {
        const std::uint64_t image_size = image_->size();
        if (image_size < kSuperblockOffset) {
            add(DiagnosticCode::ImageTooSmall,
                "image is smaller than the 64 KiB superblock offset", UINT64_MAX,
                image_size);
            return false;
        }
        if (image_size < kSuperblockOffset + kSuperblockMinimumSize) {
            add(DiagnosticCode::SuperblockOutOfRange,
                "superblock is truncated", UINT64_MAX, kSuperblockOffset);
            return false;
        }

        std::uint8_t raw[kSuperblockMinimumSize]{};
        if (!image_->read(kSuperblockOffset, raw, sizeof(raw))) {
            add(DiagnosticCode::IoError, "failed to read the superblock",
                UINT64_MAX, kSuperblockOffset);
            return false;
        }

        superblock_.block_count = load_le32(raw);
        superblock_.free_blocks = load_le32(raw + 4);
        superblock_.root_block = load_le32(raw + 8);
        superblock_.journal_start = load_le32(raw + 12);
        superblock_.journal_blocks = load_le32(raw + 20);
        superblock_.block_size = load_le16(raw + 44);
        superblock_.tree_height = load_le16(raw + 68);
        superblock_.bmap_nr = load_le16(raw + 70);
        superblock_.version = load_le16(raw + 72);
        std::memcpy(raw_magic_, raw + 52, sizeof(raw_magic_));

        report_.stats.block_count = superblock_.block_count;
        report_.stats.root_block = superblock_.root_block;
        report_.stats.block_size = superblock_.block_size;
        report_.stats.tree_height = superblock_.tree_height;
        report_.stats.journal_start = superblock_.journal_start;
        report_.stats.journal_blocks = superblock_.journal_blocks;
        report_.stats.bitmap_blocks = superblock_.bmap_nr;
        return true;
    }

    void validate_superblock() {
        const bool magic2 = std::memcmp(raw_magic_, "ReIsEr2Fs", 9) == 0;
        const bool magic3 = std::memcmp(raw_magic_, "ReIsEr3Fs", 9) == 0;
        if (!magic2 && !magic3) {
            add(DiagnosticCode::BadMagic,
                "superblock magic is neither ReIsEr2Fs nor ReIsEr3Fs",
                UINT64_MAX, kSuperblockOffset + 52);
        }

        const std::uint16_t block_size = superblock_.block_size;
        if (block_size < 4096 ||
            (block_size & static_cast<std::uint16_t>(block_size - 1)) != 0) {
            add(DiagnosticCode::BadBlockSize,
                "s_blocksize must be a power of two and at least 4096 bytes",
                UINT64_MAX, kSuperblockOffset + 44);
            return;
        }

        if (superblock_.block_count == 0) {
            add(DiagnosticCode::BadBlockCount,
                "s_block_count must be non-zero", UINT64_MAX,
                kSuperblockOffset);
            return;
        }
        if (superblock_.free_blocks > superblock_.block_count) {
            add(DiagnosticCode::BadFreeBlockCount,
                "s_free_blocks exceeds s_block_count", UINT64_MAX,
                kSuperblockOffset + 4);
        }

        superblock_.superblock_block = kSuperblockOffset / block_size;
        superblock_.bits_per_bitmap =
            static_cast<std::uint64_t>(block_size) * 8ULL;

        std::uint64_t required_size = 0;
        if (!checked_mul(superblock_.block_count, block_size, required_size)) {
            add(DiagnosticCode::BadBlockCount,
                "s_block_count * s_blocksize overflows", UINT64_MAX,
                kSuperblockOffset);
            return;
        }
        if (required_size > image_->size()) {
            add(DiagnosticCode::ImageTooSmall,
                "image is shorter than s_block_count * s_blocksize",
                UINT64_MAX, required_size);
        }

        if (superblock_.root_block == 0 ||
            superblock_.root_block >= superblock_.block_count) {
            add(DiagnosticCode::BadRootBlock,
                "s_root_block is outside the filesystem", superblock_.root_block,
                kSuperblockOffset + 8);
        }
        if (superblock_.tree_height < 2 || superblock_.tree_height > 5) {
            add(DiagnosticCode::BadTreeHeight,
                "s_tree_height is outside the valid range 2..5",
                UINT64_MAX, kSuperblockOffset + 68);
        }

        const std::uint64_t expected_bitmaps =
            (static_cast<std::uint64_t>(superblock_.block_count) +
             superblock_.bits_per_bitmap - 1ULL) /
            superblock_.bits_per_bitmap;
        if (superblock_.bmap_nr == 0 ||
            expected_bitmaps > std::numeric_limits<std::uint16_t>::max() ||
            static_cast<std::uint64_t>(superblock_.bmap_nr) !=
                expected_bitmaps) {
            add(DiagnosticCode::BadBitmapCount,
                "s_bmap_nr does not cover the filesystem block count",
                UINT64_MAX, kSuperblockOffset + 70);
        }

        for (std::uint32_t i = 0; i < superblock_.bmap_nr; ++i) {
            const std::uint64_t bitmap_block = bitmap_block_number(i);
            if (bitmap_block >= superblock_.block_count) {
                add(DiagnosticCode::BitmapBlockOutOfRange,
                    "declared bitmap block lies outside s_block_count",
                    bitmap_block);
            }
        }

        validate_journal();
    }

    void validate_journal() {
        const std::uint64_t start = superblock_.journal_start;
        const std::uint64_t length = superblock_.journal_blocks;
        std::uint64_t end = 0;
        if (!checked_add(start, length, end)) {
            add(DiagnosticCode::JournalOverflow,
                "journal block interval overflows 64 bits", start);
            return;
        }
        if (length == 0 || end > superblock_.block_count) {
            add(DiagnosticCode::JournalOutOfRange,
                "journal block interval is empty or exceeds s_block_count",
                start);
        }
        std::uint64_t byte_start = 0;
        std::uint64_t byte_length = 0;
        std::uint64_t byte_end = 0;
        if (!checked_mul(start, superblock_.block_size, byte_start) ||
            !checked_mul(length, superblock_.block_size, byte_length) ||
            !checked_add(byte_start, byte_length, byte_end)) {
            add(DiagnosticCode::JournalOverflow,
                "journal byte interval overflows 64 bits", start);
        }

        if (start <= superblock_.superblock_block) {
            add(DiagnosticCode::JournalOverlapsReserved,
                "journal overlaps the superblock reserved area", start);
        }
        for (std::uint32_t i = 0; i < superblock_.bmap_nr; ++i) {
            const std::uint64_t bitmap_block = bitmap_block_number(i);
            if (start <= bitmap_block && end > bitmap_block) {
                add(DiagnosticCode::JournalOverlapsReserved,
                    "journal overlaps a bitmap block", bitmap_block);
            }
        }
    }

    std::uint64_t bitmap_block_number(std::uint32_t index) const {
        if (index == 0) {
            return superblock_.superblock_block + 1ULL;
        }
        return static_cast<std::uint64_t>(index) * superblock_.bits_per_bitmap;
    }

    void build_bitmap_store() {
        const std::uint64_t cache_budget = 16ULL * 1024ULL * 1024ULL;
        const std::uint64_t per_block = superblock_.block_size;
        bitmap_cache_limit_ = std::max<std::size_t>(
            1, static_cast<std::size_t>(cache_budget / per_block));
    }

    bool bitmap_bit(std::uint32_t block, bool &known) {
        known = false;
        if (block >= superblock_.block_count) {
            return false;
        }
        const std::uint32_t bitmap_index =
            static_cast<std::uint32_t>(block / superblock_.bits_per_bitmap);
        if (bitmap_index >= superblock_.bmap_nr) {
            return false;
        }
        const std::uint64_t bit_index =
            static_cast<std::uint64_t>(block) % superblock_.bits_per_bitmap;
        auto cached = bitmap_cache_.find(bitmap_index);
        std::shared_ptr<std::vector<std::uint8_t>> data;
        if (cached != bitmap_cache_.end()) {
            data = cached->second;
        } else {
            if (bitmap_failures_.count(bitmap_index) != 0) {
                return false;
            }
            const std::uint64_t storage_block =
                bitmap_block_number(bitmap_index);
            if (storage_block >= superblock_.block_count) {
                bitmap_failures_.insert(bitmap_index);
                return false;
            }
            std::vector<std::uint8_t> raw;
            if (!read_block(static_cast<std::uint32_t>(storage_block), raw,
                            DiagnosticCode::BitmapReadError)) {
                bitmap_failures_.insert(bitmap_index);
                return false;
            }
            data = std::make_shared<std::vector<std::uint8_t>>(std::move(raw));
            bitmap_cache_[bitmap_index] = data;
            bitmap_lru_.push_back(bitmap_index);
            while (bitmap_lru_.size() > bitmap_cache_limit_) {
                const std::uint32_t victim = bitmap_lru_.front();
                bitmap_lru_.pop_front();
                bitmap_cache_.erase(victim);
            }
        }
        if (bit_index >= data->size() * 8ULL) {
            return false;
        }
        const std::size_t byte_index = static_cast<std::size_t>(bit_index / 8);
        const std::uint8_t mask =
            static_cast<std::uint8_t>(1U << (bit_index % 8));
        known = true;
        return ((*data)[byte_index] & mask) != 0;
    }

    void validate_bitmap_identities() {
        if (superblock_.bmap_nr == 0) {
            return;
        }
        for (std::uint32_t i = 0; i < superblock_.bmap_nr; ++i) {
            const std::uint64_t block64 = bitmap_block_number(i);
            if (block64 >= superblock_.block_count) {
                continue;
            }
            bool known = false;
            const bool allocated =
                bitmap_bit(static_cast<std::uint32_t>(block64), known);
            if (known && !allocated) {
                add(DiagnosticCode::BitmapBlockNotAllocated,
                    "bitmap block is marked free in its own bitmap", block64);
            }
        }
    }

    bool is_system_reserved(std::uint64_t block) const {
        if (block <= superblock_.superblock_block) {
            return true;
        }
        if (block == superblock_.superblock_block + 1ULL) {
            return true;
        }
        if (block % superblock_.bits_per_bitmap == 0) {
            const std::uint64_t index = block / superblock_.bits_per_bitmap;
            if (index > 0 && index < superblock_.bmap_nr) {
                return true;
            }
        }
        const std::uint64_t journal_end =
            static_cast<std::uint64_t>(superblock_.journal_start) +
            superblock_.journal_blocks;
        return block >= superblock_.journal_start && block < journal_end;
    }

    void audit_node(std::uint32_t block, std::uint16_t expected_level,
                    const KeyBounds &bounds) {
        if (block >= superblock_.block_count) {
            add(DiagnosticCode::NodeBlockOutOfRange,
                "tree node block exceeds s_block_count", block);
            return;
        }
        if (active_nodes_.count(block) != 0) {
            std::ostringstream message;
            message << "S+Tree pointer cycle ending at block " << block;
            add(DiagnosticCode::NodeCycle, message.str(), block);
            return;
        }
        if (visited_nodes_.count(block) != 0) {
            add(DiagnosticCode::NodeAlreadyVisited,
                "tree node is reachable more than once", block);
            return;
        }
        if (visited_nodes_.size() >= options_.max_tree_nodes) {
            if (!node_limit_reported_) {
                add(DiagnosticCode::NodeLimitExceeded,
                    "tree traversal exceeded the configured node limit", block);
                node_limit_reported_ = true;
            }
            return;
        }
        if (is_system_reserved(block)) {
            add(DiagnosticCode::NodeBlockReserved,
                "tree node overlaps boot, superblock, bitmap or journal area",
                block);
        }

        std::vector<std::uint8_t> buffer;
        if (!read_block(block, buffer, DiagnosticCode::NodeReadError)) {
            return;
        }

        visited_nodes_.insert(block);
        active_nodes_.insert(block);
        path_.push_back(block);
        PathGuard guard{path_, active_nodes_, block};
        ++report_.stats.tree_nodes_visited;

        if (options_.require_tree_blocks_allocated) {
            bool known = false;
            const bool allocated = bitmap_bit(block, known);
            if (known && !allocated) {
                add(DiagnosticCode::TreeNodeMarkedFree,
                    "formatted tree node is marked free in the bitmap", block);
            }
        }

        const BlockHead head = decode_block_head(buffer.data());
        if (head.level != expected_level || head.level == 0 ||
            head.level > 5) {
            std::ostringstream message;
            message << "node level " << head.level << " does not match expected "
                    << expected_level;
            add(DiagnosticCode::BadNodeLevel, message.str(), block);
            return;
        }

        if (head.level == 1) {
            audit_leaf(block, buffer, head, bounds);
        } else {
            audit_internal(block, buffer, head, bounds);
        }
    }

    void audit_internal(std::uint32_t block,
                        const std::vector<std::uint8_t> &buffer,
                        const BlockHead &head, const KeyBounds &bounds) {
        const std::uint64_t key_count = head.item_count;
        const std::uint64_t child_count = key_count + 1ULL;
        const std::uint64_t keys_start = kDiskBlockHeadSize;
        const std::uint64_t children_start = keys_start + key_count * kKeySize;
        const std::uint64_t children_end =
            children_start + child_count * kDiskChildSize;
        if (children_end > superblock_.block_size) {
            add(DiagnosticCode::BadNodeItemCount,
                "internal key/child arrays exceed the block size", block);
            return;
        }

        const std::uint64_t expected_free =
            static_cast<std::uint64_t>(superblock_.block_size) - children_end;
        if (head.free_space != expected_free) {
            add(DiagnosticCode::BadNodeFreeSpace,
                "internal blk_free_space does not match the key/child layout",
                block);
        }

        std::vector<Key> keys(static_cast<std::size_t>(key_count));
        for (std::uint32_t i = 0; i < head.item_count; ++i) {
            const std::uint8_t *raw =
                buffer.data() + keys_start + static_cast<std::uint64_t>(i) *
                                                  kKeySize;
            keys[i] = decode_key(raw);
            if (i > 0 && !key_less(keys[i - 1], keys[i])) {
                add(DiagnosticCode::InternalKeyOrder,
                    "internal separator keys are not strictly increasing",
                    block);
            }
            if (key_out_of_bounds(keys[i], bounds)) {
                add(DiagnosticCode::InternalKeyOutOfBounds,
                    "separator key " + key_string(keys[i]) +
                        " violates the parent bound",
                    block);
            }
        }

        for (std::uint32_t i = 0; i <= head.item_count; ++i) {
            const std::uint8_t *raw =
                buffer.data() + children_start +
                static_cast<std::uint64_t>(i) * kDiskChildSize;
            const std::uint32_t child_block = load_le32(raw);
            if (child_block >= superblock_.block_count) {
                add(DiagnosticCode::InternalChildOutOfRange,
                    "disk_child points outside s_block_count", block);
                continue;
            }

            KeyBounds child_bounds;
            child_bounds.lower = bounds.lower;
            child_bounds.upper = bounds.upper;
            if (head.item_count == 0) {
                // The single child inherits both parent boundaries.
            } else if (i == 0) {
                child_bounds.upper = keys[0];
            } else if (i == head.item_count) {
                child_bounds.lower = keys[head.item_count - 1];
            } else {
                child_bounds.lower = keys[i - 1];
                child_bounds.upper = keys[i];
            }

            audit_node(child_block,
                       static_cast<std::uint16_t>(head.level - 1),
                       child_bounds);
        }
    }

    void audit_leaf(std::uint32_t block,
                    const std::vector<std::uint8_t> &buffer,
                    const BlockHead &head, const KeyBounds &bounds) {
        const std::uint64_t header_end =
            kDiskBlockHeadSize +
            static_cast<std::uint64_t>(head.item_count) * kItemHeadSize;
        if (header_end > superblock_.block_size) {
            add(DiagnosticCode::LeafItemHeaderOverflow,
                "item_head array exceeds the block size", block);
            return;
        }

        struct ItemView {
            Key key;
            std::uint16_t location = 0;
            std::uint16_t length = 0;
            std::uint32_t index = 0;
        };
        std::vector<ItemView> items;
        items.reserve(head.item_count);

        std::uint64_t total_length = 0;
        bool previous_key_set = false;
        Key previous_key;

        for (std::uint32_t i = 0; i < head.item_count; ++i) {
            const std::uint64_t item_offset =
                kDiskBlockHeadSize + static_cast<std::uint64_t>(i) * kItemHeadSize;
            const std::uint8_t *raw = buffer.data() + item_offset;
            ItemView item;
            item.index = i;
            item.key = decode_key(raw);
            item.length = load_le16(raw + 18);
            item.location = load_le16(raw + 20);

            if (previous_key_set && !key_less(previous_key, item.key)) {
                add(DiagnosticCode::LeafKeyOrder,
                    "leaf item keys are not strictly increasing", block);
            }
            previous_key = item.key;
            previous_key_set = true;

            if (key_out_of_bounds(item.key, bounds)) {
                add(DiagnosticCode::LeafKeyOutOfBounds,
                    "leaf item key " + key_string(item.key) +
                        " violates its parent separator",
                    block);
            }

            const std::uint64_t location = item.location;
            const std::uint64_t length = item.length;
            std::uint64_t end = 0;
            if (location < header_end ||
                !checked_add(location, length, end) ||
                end > superblock_.block_size) {
                std::ostringstream message;
                message << "item " << i << " range [" << location << ","
                        << location + length << ") is outside ["
                        << header_end << "," << superblock_.block_size << ")";
                add(DiagnosticCode::LeafItemOutOfBounds, message.str(), block);
            }

            total_length += length;
            ++report_.stats.leaf_items;
            items.push_back(item);
        }

        std::vector<ItemView> bodies;
        bodies.reserve(items.size());
        for (const ItemView &item : items) {
            if (item.length != 0) {
                bodies.push_back(item);
            }
        }
        std::sort(bodies.begin(), bodies.end(),
                  [](const ItemView &a, const ItemView &b) {
                      if (a.location != b.location) {
                          return a.location < b.location;
                      }
                      return a.index < b.index;
                  });
        std::uint64_t highest_end = 0;
        for (std::size_t i = 0; i < bodies.size(); ++i) {
            const std::uint64_t start = bodies[i].location;
            const std::uint64_t end = start + bodies[i].length;
            if (i > 0 && start < highest_end) {
                std::ostringstream message;
                message << "item " << bodies[i - 1].index << " overlaps item "
                        << bodies[i].index;
                add(DiagnosticCode::LeafItemOverlap, message.str(), block);
            }
            highest_end = std::max(highest_end, end);
        }

        const std::uint64_t available =
            static_cast<std::uint64_t>(superblock_.block_size) - header_end;
        if (total_length > available) {
            add(DiagnosticCode::LeafFreeSpaceMismatch,
                "item bodies exceed the leaf payload area", block);
        } else {
            const std::uint64_t expected_free = available - total_length;
            if (head.free_space != expected_free) {
                add(DiagnosticCode::LeafFreeSpaceMismatch,
                    "leaf blk_free_space does not match item bodies", block);
            }
        }

        if (options_.require_contiguous_leaf_bodies) {
            std::uint64_t cursor = superblock_.block_size;
            bool packed = true;
            for (auto it = bodies.rbegin(); it != bodies.rend(); ++it) {
                const std::uint64_t end =
                    static_cast<std::uint64_t>(it->location) + it->length;
                if (end != cursor) {
                    packed = false;
                    break;
                }
                cursor = it->location;
            }
            if (bodies.empty()) {
                cursor = superblock_.block_size;
            }
            const std::uint64_t expected_start =
                static_cast<std::uint64_t>(superblock_.block_size) - total_length;
            if (!packed || cursor != expected_start) {
                add(DiagnosticCode::LeafBodyNotPacked,
                    "item bodies are not packed contiguously against the block end",
                    block);
            }
        }

        for (const ItemView &item : items) {
            if (item.key.type() != kTypeIndirect) {
                continue;
            }
            ++report_.stats.indirect_items;
            if (item.length % 4 != 0) {
                add(DiagnosticCode::IndirectBadLength,
                    "indirect item length is not a multiple of four", block);
                continue;
            }
            const std::uint32_t count = item.length / 4U;
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::uint32_t data_block =
                    load_le32(buffer.data() + item.location +
                              static_cast<std::uint64_t>(i) * 4ULL);
                ++report_.stats.indirect_blocks;
                audit_indirect_block(block, item.key, data_block);
            }
        }
    }

    void audit_indirect_block(std::uint32_t item_block, const Key &owner_key,
                              std::uint32_t data_block) {
        if (data_block >= superblock_.block_count) {
            add(DiagnosticCode::IndirectBlockOutOfRange,
                "indirect pointer exceeds s_block_count", data_block);
        } else if (is_system_reserved(data_block)) {
            add(DiagnosticCode::IndirectBlockReserved,
                "indirect pointer targets superblock, bitmap or journal area",
                data_block);
        } else {
            bool known = false;
            const bool allocated = bitmap_bit(data_block, known);
            if (known && !allocated) {
                add(DiagnosticCode::IndirectBlockFree,
                    "indirect pointer targets a block marked free", data_block);
            }
        }

        const BlockOwner owner{owner_key.dir_id, owner_key.objectid};
        auto previous = block_references_.find(data_block);
        if (previous == block_references_.end()) {
            block_references_[data_block] = owner;
        } else {
            std::ostringstream message;
            message << "physical block " << data_block
                    << " is referenced again by object " << owner.dir_id << "/"
                    << owner.objectid;
            const bool same_object =
                previous->second.dir_id == owner.dir_id &&
                previous->second.objectid == owner.objectid;
            add(same_object ? DiagnosticCode::DuplicateBlockWithinObject
                            : DiagnosticCode::DuplicateBlockAcrossObjects,
                message.str(), data_block);
        }
        (void)item_block;
    }

    AuditOptions options_;
    AuditReport report_;
    ImageReader *image_ = nullptr;
    Superblock superblock_;
    std::uint8_t raw_magic_[10]{};

    std::vector<std::uint32_t> path_;
    std::set<std::uint32_t> active_nodes_;
    std::set<std::uint32_t> visited_nodes_;
    bool node_limit_reported_ = false;

    std::unordered_map<std::uint32_t,
                       std::shared_ptr<std::vector<std::uint8_t>>>
        bitmap_cache_;
    std::deque<std::uint32_t> bitmap_lru_;
    std::set<std::uint32_t> bitmap_failures_;
    std::size_t bitmap_cache_limit_ = 1;

    std::map<std::uint32_t, BlockOwner> block_references_;
};

} // namespace

std::string AuditReport::summary() const {
    std::ostringstream out;
    if (diagnostics.empty()) {
        out << "ReiserFS audit passed: " << stats.tree_nodes_visited
            << " tree nodes, " << stats.leaf_items << " leaf items, "
            << stats.indirect_blocks << " indirect block references";
        return out.str();
    }
    out << "ReiserFS audit failed with " << diagnostics.size()
        << " diagnostic(s); first: " << diagnostic_code_name(
                                              diagnostics.front().code)
        << ": " << diagnostics.front().message;
    return out.str();
}

AuditReport audit_image(ImageReader &image, const AuditOptions &options) {
    Auditor auditor(options);
    return auditor.run(image);
}

AuditReport audit_image_file(const std::string &path,
                             const AuditOptions &options) {
    FileImageReader reader(path);
    if (!reader.is_open()) {
        AuditReport report;
        report.diagnostics.push_back(
            Diagnostic{DiagnosticCode::IoError, UINT64_MAX, UINT64_MAX,
                       "unable to open image file: " + path});
        return report;
    }
    Auditor auditor(options);
    return auditor.run(reader);
}

AuditReport audit_image_bytes(const void *data, std::size_t size,
                              const AuditOptions &options) {
    if (data == nullptr && size != 0) {
        AuditReport report;
        report.diagnostics.push_back(
            Diagnostic{DiagnosticCode::IoError, UINT64_MAX, UINT64_MAX,
                       "image data pointer is null"});
        return report;
    }
    MemoryImageReader reader(data, size);
    Auditor auditor(options);
    return auditor.run(reader);
}

std::string diagnostic_code_name(DiagnosticCode code) {
    switch (code) {
#define REISERFS_DIAGNOSTIC_NAME(name)                                         \
    case DiagnosticCode::name:                                                 \
        return #name
        REISERFS_DIAGNOSTIC_NAME(IoError);
        REISERFS_DIAGNOSTIC_NAME(ImageTooSmall);
        REISERFS_DIAGNOSTIC_NAME(SuperblockOutOfRange);
        REISERFS_DIAGNOSTIC_NAME(BadMagic);
        REISERFS_DIAGNOSTIC_NAME(BadBlockSize);
        REISERFS_DIAGNOSTIC_NAME(BadBlockCount);
        REISERFS_DIAGNOSTIC_NAME(BadRootBlock);
        REISERFS_DIAGNOSTIC_NAME(BadTreeHeight);
        REISERFS_DIAGNOSTIC_NAME(BadBitmapCount);
        REISERFS_DIAGNOSTIC_NAME(BadFreeBlockCount);
        REISERFS_DIAGNOSTIC_NAME(BitmapBlockOutOfRange);
        REISERFS_DIAGNOSTIC_NAME(BitmapReadError);
        REISERFS_DIAGNOSTIC_NAME(BitmapBlockNotAllocated);
        REISERFS_DIAGNOSTIC_NAME(JournalOverflow);
        REISERFS_DIAGNOSTIC_NAME(JournalOutOfRange);
        REISERFS_DIAGNOSTIC_NAME(JournalOverlapsReserved);
        REISERFS_DIAGNOSTIC_NAME(NodeBlockOutOfRange);
        REISERFS_DIAGNOSTIC_NAME(NodeBlockReserved);
        REISERFS_DIAGNOSTIC_NAME(NodeReadError);
        REISERFS_DIAGNOSTIC_NAME(NodeCycle);
        REISERFS_DIAGNOSTIC_NAME(NodeAlreadyVisited);
        REISERFS_DIAGNOSTIC_NAME(NodeLimitExceeded);
        REISERFS_DIAGNOSTIC_NAME(BadNodeLevel);
        REISERFS_DIAGNOSTIC_NAME(BadNodeItemCount);
        REISERFS_DIAGNOSTIC_NAME(BadNodeFreeSpace);
        REISERFS_DIAGNOSTIC_NAME(InternalKeyOrder);
        REISERFS_DIAGNOSTIC_NAME(InternalKeyOutOfBounds);
        REISERFS_DIAGNOSTIC_NAME(InternalChildOutOfRange);
        REISERFS_DIAGNOSTIC_NAME(InternalLayout);
        REISERFS_DIAGNOSTIC_NAME(LeafKeyOrder);
        REISERFS_DIAGNOSTIC_NAME(LeafKeyOutOfBounds);
        REISERFS_DIAGNOSTIC_NAME(LeafItemHeaderOverflow);
        REISERFS_DIAGNOSTIC_NAME(LeafItemOutOfBounds);
        REISERFS_DIAGNOSTIC_NAME(LeafItemOverlap);
        REISERFS_DIAGNOSTIC_NAME(LeafFreeSpaceMismatch);
        REISERFS_DIAGNOSTIC_NAME(LeafBodyNotPacked);
        REISERFS_DIAGNOSTIC_NAME(TreeNodeMarkedFree);
        REISERFS_DIAGNOSTIC_NAME(TreeNodeOverlapsData);
        REISERFS_DIAGNOSTIC_NAME(IndirectBadLength);
        REISERFS_DIAGNOSTIC_NAME(IndirectBlockOutOfRange);
        REISERFS_DIAGNOSTIC_NAME(IndirectBlockFree);
        REISERFS_DIAGNOSTIC_NAME(IndirectBlockReserved);
        REISERFS_DIAGNOSTIC_NAME(IndirectBlockIsMetadata);
        REISERFS_DIAGNOSTIC_NAME(DuplicateBlockWithinObject);
        REISERFS_DIAGNOSTIC_NAME(DuplicateBlockAcrossObjects);
#undef REISERFS_DIAGNOSTIC_NAME
    }
    return "UnknownDiagnostic";
}

} // namespace reiserfs
