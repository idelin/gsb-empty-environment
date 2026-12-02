#include "qnx6_audit.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace qnx6 {

bool AuditReport::ok() const {
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::error) {
            return false;
        }
    }
    return selected.has_value();
}

const char* to_string(FindingCode code) {
    switch (code) {
        case FindingCode::image_too_small:
            return "image_too_small";
        case FindingCode::io_error:
            return "io_error";
        case FindingCode::superblock_bad_magic:
            return "superblock_bad_magic";
        case FindingCode::superblock_bad_checksum:
            return "superblock_bad_checksum";
        case FindingCode::superblock_bad_blocksize:
            return "superblock_bad_blocksize";
        case FindingCode::superblock_bad_inode_count:
            return "superblock_bad_inode_count";
        case FindingCode::superblock_bad_block_count:
            return "superblock_bad_block_count";
        case FindingCode::superblock_bad_root_levels:
            return "superblock_bad_root_levels";
        case FindingCode::superblock_layout_mismatch:
            return "superblock_layout_mismatch";
        case FindingCode::superblock_serial_tie:
            return "superblock_serial_tie";
        case FindingCode::no_valid_superblock:
            return "no_valid_superblock";
        case FindingCode::tree_levels_out_of_range:
            return "tree_levels_out_of_range";
        case FindingCode::tree_block_out_of_range:
            return "tree_block_out_of_range";
        case FindingCode::tree_block_reserved:
            return "tree_block_reserved";
        case FindingCode::tree_cycle:
            return "tree_cycle";
        case FindingCode::tree_block_reused:
            return "tree_block_reused";
        case FindingCode::tree_budget_exceeded:
            return "tree_budget_exceeded";
        case FindingCode::tree_hole_in_used_range:
            return "tree_hole_in_used_range";
        case FindingCode::inode_tree_truncated:
            return "inode_tree_truncated";
        case FindingCode::inode_read_error:
            return "inode_read_error";
        case FindingCode::inode_levels_out_of_range:
            return "inode_levels_out_of_range";
        case FindingCode::file_block_out_of_range:
            return "file_block_out_of_range";
        case FindingCode::file_block_reserved:
            return "file_block_reserved";
        case FindingCode::file_block_reused:
            return "file_block_reused";
        case FindingCode::file_block_unallocated:
            return "file_block_unallocated";
        case FindingCode::block_cross_owner:
            return "block_cross_owner";
        case FindingCode::bitmap_tree_invalid:
            return "bitmap_tree_invalid";
        case FindingCode::bitmap_too_small:
            return "bitmap_too_small";
        case FindingCode::invalid_directory_entry:
            return "invalid_directory_entry";
        case FindingCode::invalid_directory_inode:
            return "invalid_directory_inode";
        case FindingCode::long_filename_slot_out_of_range:
            return "long_filename_slot_out_of_range";
        case FindingCode::long_filename_invalid:
            return "long_filename_invalid";
        case FindingCode::directory_cycle:
            return "directory_cycle";
        case FindingCode::directory_multiple_parents:
            return "directory_multiple_parents";
    }
    return "unknown";
}

std::uint32_t crc32_be(const std::uint8_t* data, std::size_t size) {
    std::uint32_t crc = 0;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= static_cast<std::uint32_t>(data[i]) << 24;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80000000u) != 0
                      ? (crc << 1) ^ 0x04C11DB7u
                      : crc << 1;
        }
    }
    return crc;
}

namespace {

constexpr std::uint64_t kMaxFindings = 100000;
constexpr std::uint32_t kRootInode = 1;

std::uint16_t read_le16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0]) |
           (static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t read_le32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t read_le64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(read_le32(p)) |
           (static_cast<std::uint64_t>(read_le32(p + 4)) << 32);
}

std::uint64_t saturating_pow(std::uint64_t base, std::uint8_t exponent) {
    std::uint64_t result = 1;
    for (std::uint8_t i = 0; i < exponent; ++i) {
        if (base != 0 && result > std::numeric_limits<std::uint64_t>::max() / base) {
            return std::numeric_limits<std::uint64_t>::max();
        }
        result *= base;
    }
    return result;
}

std::uint64_t saturating_mul(std::uint64_t a, std::uint64_t b) {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return a * b;
}

bool checked_add(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
    if (a > std::numeric_limits<std::uint64_t>::max() - b) {
        return false;
    }
    out = a + b;
    return true;
}

bool checked_mul(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) {
        return false;
    }
    out = a * b;
    return true;
}

enum class OwnerKind {
    inode_tree,
    bitmap_tree,
    longfile_tree,
    file
};

struct Owner {
    OwnerKind kind = OwnerKind::file;
    std::uint32_t inode = 0;

    bool operator==(const Owner& other) const {
        return kind == other.kind && inode == other.inode;
    }
};

std::string owner_name(const Owner& owner) {
    switch (owner.kind) {
        case OwnerKind::inode_tree:
            return "inode metadata tree";
        case OwnerKind::bitmap_tree:
            return "bitmap metadata tree";
        case OwnerKind::longfile_tree:
            return "longfilename metadata tree";
        case OwnerKind::file:
            return "inode " + std::to_string(owner.inode) + " data tree";
    }
    return "unknown owner";
}

struct TreeWalk {
    bool ok = true;
    bool stopped = false;
    std::uint8_t levels = 0;
    std::uint64_t leaf_capacity = 0;
    std::vector<std::uint32_t> indirect_blocks;
    std::unordered_map<std::uint64_t, std::uint32_t> leaves;
};

struct InodeRecord {
    std::uint32_t id = 0;
    std::uint64_t size = 0;
    std::uint16_t mode = 0;
    std::uint8_t status = 0;
    std::uint8_t levels = 0;
    std::uint32_t ptr[16] = {};
    TreeWalk tree;
    bool directory = false;
};

struct DirectoryGraph {
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> children;
    std::unordered_map<std::uint32_t, std::uint32_t> parents;
    std::unordered_map<std::uint32_t, std::uint32_t> parent_count;
};

class Auditor {
public:
    Auditor(const std::uint8_t* image, std::size_t size, const AuditOptions& options)
        : image_(image), size_(size), options_(options) {}

    AuditReport run() {
        try {
            audit();
        } catch (const std::bad_alloc&) {
            add(FindingCode::io_error, Severity::error, 0, kHole, 0,
                "memory allocation failed");
        }
        return std::move(report_);
    }

private:
    void add(FindingCode code, Severity severity, std::uint64_t offset,
             std::uint32_t block, std::uint32_t inode,
             const std::string& detail) {
        if (report_.findings.size() >= kMaxFindings) {
            return;
        }
        Finding finding;
        finding.code = code;
        finding.severity = severity;
        finding.image_offset = offset;
        finding.block = block;
        finding.inode = inode;
        finding.detail = detail;
        report_.findings.push_back(std::move(finding));
    }

    bool read_at(std::uint64_t offset, void* output, std::size_t length) const {
        if (offset > size_ || length > size_ - static_cast<std::size_t>(offset)) {
            return false;
        }
        std::memcpy(output, image_ + static_cast<std::size_t>(offset), length);
        return true;
    }

    bool parse_root(const std::uint8_t* raw, RootNode& root) const {
        root.size = read_le64(raw);
        for (std::size_t i = 0; i < 16; ++i) {
            root.ptr[i] = read_le32(raw + 8 + i * 4);
        }
        root.levels = raw[72];
        root.mode = raw[73];
        return true;
    }

    SuperblockInfo parse_superblock(std::uint64_t offset, int index) {
        SuperblockInfo info;
        info.image_offset = offset;
        std::array<std::uint8_t, kSuperblockSize> raw{};
        if (!read_at(offset, raw.data(), raw.size())) {
            add(FindingCode::io_error, Severity::error, offset, kHole, 0,
                "superblock extends beyond image");
            return info;
        }

        info.stored_checksum = read_le32(raw.data() + 4);
        info.computed_checksum = crc32_be(raw.data() + 8, 504);
        info.serial = read_le64(raw.data() + 8);
        info.blocksize = read_le32(raw.data() + 48);
        info.num_inodes = read_le32(raw.data() + 52);
        info.num_blocks = read_le32(raw.data() + 60);
        parse_root(raw.data() + 72, info.inodes);
        parse_root(raw.data() + 152, info.bitmap);
        parse_root(raw.data() + 232, info.longfile);

        info.magic_valid = read_le32(raw.data()) == kSuperblockMagic;
        info.checksum_valid = info.stored_checksum == info.computed_checksum;
        info.fields_valid = true;

        if (!info.magic_valid) {
            add(FindingCode::superblock_bad_magic, Severity::warning, offset,
                kHole, 0, "superblock magic mismatch");
        }
        if (!info.checksum_valid) {
            add(FindingCode::superblock_bad_checksum, Severity::warning, offset,
                kHole, 0, "CRC-32BE mismatch");
        }

        const std::uint32_t bs = info.blocksize;
        if (bs < 512 || bs > 4096 || (bs & (bs - 1)) != 0) {
            info.fields_valid = false;
            add(FindingCode::superblock_bad_blocksize, Severity::warning, offset,
                kHole, 0, "s_blocksize must be a power of two in [512, 4096]");
        }
        if (info.num_inodes == 0) {
            info.fields_valid = false;
            add(FindingCode::superblock_bad_inode_count, Severity::warning,
                offset, kHole, 0, "s_num_inodes is zero");
        }
        if (info.num_blocks == 0) {
            info.fields_valid = false;
            add(FindingCode::superblock_bad_block_count, Severity::warning,
                offset, kHole, 0, "s_num_blocks is zero");
        }
        for (const RootNode* root : {&info.inodes, &info.bitmap, &info.longfile}) {
            if (root->levels > kMaxTreeLevels) {
                info.fields_valid = false;
                add(FindingCode::superblock_bad_root_levels, Severity::warning,
                    offset, kHole, 0, "root node levels exceed 6");
            }
        }

        if (info.fields_valid) {
            std::uint64_t data_bytes = 0;
            std::uint64_t data_end = 0;
            if (!checked_mul(info.num_blocks, bs, data_bytes) ||
                !checked_add(kFirstDataOffset, data_bytes, data_end) ||
                data_end > backup_offset_) {
                info.fields_valid = false;
                add(FindingCode::superblock_layout_mismatch, Severity::warning,
                    offset, kHole, 0,
                    "filesystem block range does not fit before the backup superblock");
            }
        }

        info.valid = info.magic_valid && info.checksum_valid && info.fields_valid;
        report_.superblocks[index] = info;
        return info;
    }

    void select_superblock() {
        const bool valid0 = report_.superblocks[0].valid;
        const bool valid1 = report_.superblocks[1].valid;
        if (!valid0 && !valid1) {
            add(FindingCode::no_valid_superblock, Severity::error, 0, kHole, 0,
                "both primary and backup superblocks are invalid");
            return;
        }
        if (valid0 && valid1) {
            const std::uint64_t s0 = report_.superblocks[0].serial;
            const std::uint64_t s1 = report_.superblocks[1].serial;
            if (s0 > s1) {
                report_.selected = report_.superblocks[0];
                return;
            }
            if (s1 > s0) {
                report_.selected = report_.superblocks[1];
                return;
            }
            std::array<std::uint8_t, kSuperblockSize> a{};
            std::array<std::uint8_t, kSuperblockSize> b{};
            const bool read0 = read_at(report_.superblocks[0].image_offset, a.data(), a.size());
            const bool read1 = read_at(report_.superblocks[1].image_offset, b.data(), b.size());
            if (read0 && read1 && a == b) {
                report_.selected = report_.superblocks[0];
                return;
            }
            add(FindingCode::superblock_serial_tie, Severity::error, 0, kHole, 0,
                "both superblocks are valid with the same serial but different contents");
            report_.selected = report_.superblocks[0];
            return;
        }
        report_.selected = valid0 ? report_.superblocks[0] : report_.superblocks[1];
    }

    void audit() {
        if (image_ == nullptr && size_ != 0) {
            add(FindingCode::io_error, Severity::error, 0, kHole, 0,
                "null image pointer");
            return;
        }
        if (size_ < kPrimarySuperblockOffset + kSuperblockSize ||
            size_ < kSuperblockReserve + kSuperblockSize) {
            add(FindingCode::image_too_small, Severity::error, 0, kHole, 0,
                "image cannot contain both superblock locations");
            return;
        }
        backup_offset_ = static_cast<std::uint64_t>(size_) - kSuperblockReserve;
        if (backup_offset_ <= kPrimarySuperblockOffset + kSuperblockSize) {
            add(FindingCode::image_too_small, Severity::error, 0, kHole, 0,
                "superblock locations overlap");
            return;
        }

        parse_superblock(kPrimarySuperblockOffset, 0);
        parse_superblock(backup_offset_, 1);
        select_superblock();
        if (!report_.selected.has_value()) {
            return;
        }

        superblock_ = *report_.selected;
        block_size_ = superblock_.blocksize;
        ptrs_per_block_ = block_size_ / 4;
        block_shift_ = 0;
        for (std::uint32_t n = block_size_; n > 1; n >>= 1) {
            ++block_shift_;
        }

        TreeWalk inode_tree = walk_tree(superblock_.inodes,
                                        Owner{OwnerKind::inode_tree, 0},
                                        false, "inode");
        TreeWalk bitmap_tree = walk_tree(superblock_.bitmap,
                                         Owner{OwnerKind::bitmap_tree, 0},
                                         false, "bitmap");
        TreeWalk longfile_tree = walk_tree(superblock_.longfile,
                                           Owner{OwnerKind::longfile_tree, 0},
                                           false, "longfilename");

        bool bitmap_ready = prepare_bitmap(bitmap_tree);
        std::unordered_map<std::uint32_t, InodeRecord> active_inodes;
        scan_inodes(inode_tree, bitmap_ready, active_inodes);

        if (options_.check_directories) {
            audit_directories(active_inodes, longfile_tree);
        }
    }

    bool validate_block_reference(std::uint32_t block, bool file,
                                  const std::string& context) {
        if (block == kHole) {
            return false;
        }
        if (block >= superblock_.num_blocks) {
            add(file ? FindingCode::file_block_out_of_range
                     : FindingCode::tree_block_out_of_range,
                Severity::error, 0, block, 0,
                context + ": block is not below s_num_blocks");
            return false;
        }
        std::uint64_t physical = 0;
        std::uint64_t end = 0;
        if (!checked_mul(block, block_size_, physical) ||
            !checked_add(kFirstDataOffset, physical, physical) ||
            !checked_add(physical, block_size_, end) ||
            physical >= backup_offset_ || end > backup_offset_) {
            add(file ? FindingCode::file_block_reserved
                     : FindingCode::tree_block_reserved,
                Severity::error, physical, block, 0,
                context + ": block overlaps the reserved superblock area");
            return false;
        }
        return true;
    }

    const std::uint8_t* block_data(std::uint32_t block) const {
        return image_ + kFirstDataOffset +
               static_cast<std::uint64_t>(block) * block_size_;
    }

    bool claim_block(std::uint32_t block, const Owner& owner,
                     const std::string& context) {
        auto existing = owners_.find(block);
        if (existing != owners_.end()) {
            if (owner.kind == OwnerKind::file &&
                existing->second.kind != OwnerKind::file) {
                add(FindingCode::file_block_reserved, Severity::error, 0, block,
                    owner.inode,
                    context + ": file block targets system metadata area");
            }
            add(FindingCode::block_cross_owner, Severity::error, 0, block,
                owner.kind == OwnerKind::file ? owner.inode : 0,
                context + ": " + owner_name(owner) + " overlaps " +
                    owner_name(existing->second));
            return false;
        }
        owners_.emplace(block, owner);
        return true;
    }

    std::vector<std::uint32_t> read_indirect_block(std::uint32_t block) const {
        std::vector<std::uint32_t> pointers(ptrs_per_block_);
        const std::uint8_t* raw = block_data(block);
        for (std::uint32_t i = 0; i < ptrs_per_block_; ++i) {
            pointers[i] = read_le32(raw + i * 4);
        }
        return pointers;
    }

    void walk_pointers(const std::uint32_t* pointers, std::size_t count,
                       std::uint8_t remaining, std::uint64_t base_leaf,
                       const Owner& owner, bool file, TreeWalk& walk,
                       const std::string& context,
                       std::unordered_set<std::uint32_t>& active,
                       std::unordered_set<std::uint32_t>& seen) {
        if (walk.stopped) {
            return;
        }
        const std::uint64_t subcapacity =
            remaining == 0 ? 1 : saturating_pow(ptrs_per_block_, remaining);
        for (std::size_t i = 0; i < count; ++i) {
            if (walk.stopped) {
                return;
            }
            const std::uint32_t block = pointers[i];
            if (block == kHole) {
                continue;
            }
            if (visited_ >= options_.max_tree_blocks) {
                add(FindingCode::tree_budget_exceeded, Severity::error, 0, block,
                    0, context + ": traversal budget exhausted");
                walk.ok = false;
                walk.stopped = true;
                return;
            }
            ++visited_;

            if (!validate_block_reference(block, file, context)) {
                walk.ok = false;
                continue;
            }
            if (active.find(block) != active.end()) {
                add(FindingCode::tree_cycle, Severity::error, 0, block, 0,
                    context + ": indirect block points to an ancestor");
                walk.ok = false;
                continue;
            }
            if (seen.find(block) != seen.end()) {
                add(file ? FindingCode::file_block_reused
                         : FindingCode::tree_block_reused,
                    Severity::error, 0, block,
                    owner.kind == OwnerKind::file ? owner.inode : 0,
                    context + ": physical block is referenced more than once");
                walk.ok = false;
                continue;
            }

            active.insert(block);
            seen.insert(block);
            if (!claim_block(block, owner, context)) {
                walk.ok = false;
                active.erase(block);
                continue;
            }

            std::uint64_t child_base = 0;
            std::uint64_t slot_offset = 0;
            if (!checked_mul(i, subcapacity, slot_offset) ||
                !checked_add(base_leaf, slot_offset, child_base)) {
                add(FindingCode::tree_block_out_of_range, Severity::error, 0,
                    block, 0, context + ": logical tree offset overflow");
                walk.ok = false;
                active.erase(block);
                continue;
            }

            if (remaining == 0) {
                walk.leaves.emplace(child_base, block);
                if (owner.kind == OwnerKind::file) {
                    ++report_.data_blocks;
                } else {
                    ++report_.metadata_blocks;
                }
            } else {
                ++report_.metadata_blocks;
                walk.indirect_blocks.push_back(block);
                std::vector<std::uint32_t> child =
                    read_indirect_block(block);
                walk_pointers(child.data(), child.size(),
                              static_cast<std::uint8_t>(remaining - 1),
                              child_base, owner, file, walk, context, active,
                              seen);
            }
            active.erase(block);
        }
    }

    TreeWalk walk_tree(const RootNode& root, const Owner& owner, bool file,
                       const std::string& context) {
        TreeWalk walk;
        walk.levels = root.levels;
        if (root.levels > kMaxTreeLevels) {
            add(file ? FindingCode::inode_levels_out_of_range
                     : FindingCode::tree_levels_out_of_range,
                Severity::error, 0, kHole,
                owner.kind == OwnerKind::file ? owner.inode : 0,
                context + ": levels exceed 6");
            walk.ok = false;
            return walk;
        }
        walk.leaf_capacity = saturating_mul(
            16, saturating_pow(ptrs_per_block_, root.levels));
        std::unordered_set<std::uint32_t> active;
        std::unordered_set<std::uint32_t> seen;
        std::array<std::uint32_t, 16> pointers{};
        std::copy(root.ptr, root.ptr + 16, pointers.begin());
        walk_pointers(pointers.data(), pointers.size(), root.levels, 0, owner,
                      file, walk, context, active, seen);
        return walk;
    }

    bool prepare_bitmap(const TreeWalk& bitmap_tree) {
        const std::uint64_t required =
            (static_cast<std::uint64_t>(superblock_.num_blocks) + 7) / 8;
        if (superblock_.bitmap.size < required) {
            add(FindingCode::bitmap_too_small, Severity::error,
                superblock_.bitmap.size, kHole, 0,
                "bitmap tree size does not cover s_num_blocks");
            return false;
        }
        if (!bitmap_tree.ok || bitmap_tree.stopped) {
            add(FindingCode::bitmap_tree_invalid, Severity::error, 0, kHole, 0,
                "bitmap tree could not be traversed completely");
            return false;
        }
        if (required == 0) {
            bitmap_tree_ = bitmap_tree;
            return true;
        }
        const std::uint64_t last_leaf = (required - 1) / block_size_;
        for (std::uint64_t leaf = 0; leaf <= last_leaf; ++leaf) {
            if (bitmap_tree.leaves.find(leaf) == bitmap_tree.leaves.end()) {
                add(FindingCode::bitmap_tree_invalid, Severity::error,
                    leaf * block_size_, kHole, 0,
                    "bitmap tree has a hole in its used range");
                return false;
            }
        }
        bitmap_tree_ = bitmap_tree;
        return true;
    }

    bool bitmap_bit(std::uint32_t block, bool& allocated) {
        const std::uint64_t byte_offset = static_cast<std::uint64_t>(block) / 8;
        const std::uint64_t leaf = byte_offset / block_size_;
        auto it = bitmap_tree_.leaves.find(leaf);
        if (it == bitmap_tree_.leaves.end()) {
            add(FindingCode::bitmap_tree_invalid, Severity::error, byte_offset,
                block, 0, "bitmap leaf is missing");
            return false;
        }
        const std::uint8_t value =
            block_data(it->second)[byte_offset % block_size_];
        allocated = (value & (1u << (block % 8))) != 0;
        return true;
    }

    bool read_tree(const TreeWalk& tree, std::uint64_t logical_size,
                   std::uint64_t offset, void* output, std::size_t length,
                   bool& hole) const {
        hole = false;
        if (offset > logical_size || length > logical_size - offset) {
            return false;
        }
        std::uint8_t* out = static_cast<std::uint8_t*>(output);
        std::size_t done = 0;
        while (done < length) {
            const std::uint64_t position = offset + done;
            const std::uint64_t leaf = position / block_size_;
            const std::uint64_t within = position % block_size_;
            const std::size_t chunk = static_cast<std::size_t>(
                std::min<std::uint64_t>(length - done, block_size_ - within));
            auto it = tree.leaves.find(leaf);
            if (it == tree.leaves.end()) {
                hole = true;
                std::memset(out + done, 0, chunk);
            } else {
                std::memcpy(out + done, block_data(it->second) + within, chunk);
            }
            done += chunk;
        }
        return true;
    }

    void scan_inodes(const TreeWalk& inode_tree, bool bitmap_ready,
                     std::unordered_map<std::uint32_t, InodeRecord>& active) {
        const std::uint64_t required =
            saturating_mul(superblock_.num_inodes, kInodeSize);
        if (superblock_.inodes.size < required ||
            saturating_mul(inode_tree.leaf_capacity, block_size_) < required) {
            add(FindingCode::inode_tree_truncated, Severity::error, 0, kHole, 0,
                "inode tree is smaller than s_num_inodes");
        }
        if (superblock_.num_inodes > options_.max_inode_entries) {
            add(FindingCode::inode_tree_truncated, Severity::error, 0, kHole, 0,
                "s_num_inodes exceeds the configured audit budget");
            return;
        }
        if (!inode_tree.ok || inode_tree.stopped) {
            add(FindingCode::inode_tree_truncated, Severity::error, 0, kHole, 0,
                "inode tree could not be traversed completely");
        }

        for (std::uint64_t ino = 1; ino <= superblock_.num_inodes; ++ino) {
            std::array<std::uint8_t, kInodeSize> raw{};
            bool hole = false;
            if (!read_tree(inode_tree, superblock_.inodes.size,
                           (ino - 1) * kInodeSize,
                           raw.data(), raw.size(), hole)) {
                add(FindingCode::inode_read_error, Severity::error,
                    (ino - 1) * kInodeSize, kHole, static_cast<std::uint32_t>(ino),
                    "inode entry lies outside the inode tree");
                continue;
            }
            if (hole) {
                add(FindingCode::inode_read_error, Severity::error,
                    (ino - 1) * kInodeSize, kHole, static_cast<std::uint32_t>(ino),
                    "inode entry lies in a hole");
                continue;
            }

            const std::uint8_t status = raw[101];
            if (status != kInodeDirectory && status != kInodeNormal) {
                continue;
            }
            ++report_.active_inodes;

            InodeRecord record;
            record.id = static_cast<std::uint32_t>(ino);
            record.size = read_le64(raw.data());
            record.mode = read_le16(raw.data() + 32);
            record.status = status;
            record.levels = raw[100];
            for (std::size_t i = 0; i < 16; ++i) {
                record.ptr[i] = read_le32(raw.data() + 36 + i * 4);
            }
            record.directory =
                status == kInodeDirectory || (record.mode & 0170000u) == 0040000u;

            RootNode root;
            root.size = record.size;
            root.levels = record.levels;
            std::copy(record.ptr, record.ptr + 16, root.ptr);
            record.tree = walk_tree(
                root, Owner{OwnerKind::file, record.id}, true,
                "inode " + std::to_string(ino));

            if (bitmap_ready && options_.check_bitmap) {
                for (std::uint32_t block : record.tree.indirect_blocks) {
                    bool allocated = false;
                    if (bitmap_bit(block, allocated) && !allocated) {
                        add(FindingCode::file_block_unallocated, Severity::error,
                            0, block, record.id,
                            "active inode indirect block is marked free");
                    }
                }
                for (const auto& leaf : record.tree.leaves) {
                    bool allocated = false;
                    if (bitmap_bit(leaf.second, allocated) && !allocated) {
                        add(FindingCode::file_block_unallocated, Severity::error,
                            0, leaf.second, record.id,
                            "active inode references a block marked free");
                    }
                }
            }
            active.emplace(record.id, std::move(record));
        }
    }

    void audit_long_entry(std::uint32_t slot, std::uint64_t directory_offset,
                          const TreeWalk& longfile_tree,
                          std::string& name) {
        name.clear();
        std::uint64_t offset = 0;
        if (slot > (std::numeric_limits<std::uint64_t>::max() >> block_shift_)) {
            add(FindingCode::long_filename_slot_out_of_range, Severity::error,
                directory_offset, kHole, 0, "long filename slot overflows");
            return;
        }
        offset = static_cast<std::uint64_t>(slot) << block_shift_;
        if (offset + 2 > superblock_.longfile.size) {
            add(FindingCode::long_filename_slot_out_of_range, Severity::error,
                directory_offset, kHole, 0,
                "long filename slot lies beyond the longfilename tree");
            return;
        }
        if (longfile_tree.leaves.find(offset / block_size_) ==
            longfile_tree.leaves.end()) {
            add(FindingCode::long_filename_slot_out_of_range, Severity::error,
                directory_offset, kHole, 0,
                "long filename slot maps to a tree hole");
            return;
        }

        std::array<std::uint8_t, 2> size_raw{};
        bool hole = false;
        if (!read_tree(longfile_tree, superblock_.longfile.size, offset,
                       size_raw.data(), size_raw.size(), hole) ||
            hole) {
            add(FindingCode::long_filename_slot_out_of_range, Severity::error,
                directory_offset, kHole, 0,
                "long filename header cannot be read");
            return;
        }
        const std::uint16_t length = read_le16(size_raw.data());
        if (length == 0 || length > kLongNameMax ||
            offset + 2 + length > superblock_.longfile.size) {
            add(FindingCode::long_filename_invalid, Severity::error,
                directory_offset, kHole, 0,
                "long filename length exceeds its slot or QNX6 limit");
            return;
        }
        std::vector<std::uint8_t> raw(length);
        if (length != 0) {
            if (!read_tree(longfile_tree, superblock_.longfile.size,
                           offset + 2, raw.data(), raw.size(), hole) ||
                hole) {
                add(FindingCode::long_filename_invalid, Severity::error,
                    directory_offset, kHole, 0,
                    "long filename bytes cannot be read");
                return;
            }
            name.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
        }
    }

    void audit_directory(const InodeRecord& directory,
                         const TreeWalk& longfile_tree,
                         DirectoryGraph& graph) {
        const std::uint64_t entry_count = directory.size / kDirectoryEntrySize;
        if (directory.size % kDirectoryEntrySize != 0) {
            add(FindingCode::invalid_directory_entry, Severity::error,
                directory.id, kHole, directory.id,
                "directory size is not a multiple of 32 bytes");
        }
        if (entry_count > options_.max_directory_entries) {
            add(FindingCode::invalid_directory_entry, Severity::error,
                directory.id, kHole, directory.id,
                "directory exceeds the configured entry budget");
        }
        const std::uint64_t limit =
            std::min(entry_count, options_.max_directory_entries);
        for (std::uint64_t index = 0; index < limit; ++index) {
            std::array<std::uint8_t, kDirectoryEntrySize> raw{};
            bool hole = false;
            const std::uint64_t offset = index * kDirectoryEntrySize;
            if (!read_tree(directory.tree, directory.size, offset, raw.data(),
                           raw.size(), hole)) {
                add(FindingCode::invalid_directory_entry, Severity::error,
                    offset, kHole, directory.id,
                    "directory entry lies outside the inode size");
                break;
            }
            if (hole) {
                add(FindingCode::inode_read_error, Severity::error, offset,
                    kHole, directory.id,
                    "directory entry lies in a data hole");
                continue;
            }

            const std::uint32_t child = read_le32(raw.data());
            const std::uint8_t name_size = raw[4];
            if (child == 0 || name_size == 0) {
                continue;
            }

            std::string name;
            if (name_size > kShortNameMax) {
                if (options_.check_long_filenames) {
                    const std::uint32_t slot = read_le32(raw.data() + 8);
                    audit_long_entry(slot, offset, longfile_tree, name);
                }
            } else {
                name.assign(reinterpret_cast<const char*>(raw.data() + 5),
                            std::min<std::size_t>(name_size, kShortNameMax));
            }
            if (child >= superblock_.num_inodes) {
                add(FindingCode::invalid_directory_inode, Severity::error,
                    offset, kHole, directory.id,
                    "directory entry references an inode outside s_num_inodes");
                continue;
            }

            auto target = active_inodes_.find(child);
            if (name == ".") {
                if (child != directory.id) {
                    add(FindingCode::invalid_directory_entry, Severity::error,
                        offset, kHole, directory.id,
                        "dot entry does not reference its own directory");
                }
                continue;
            }
            if (name == "..") {
                if (target == active_inodes_.end() ||
                    !target->second.directory) {
                    add(FindingCode::invalid_directory_entry, Severity::error,
                        offset, kHole, directory.id,
                        "dot-dot entry does not reference a directory");
                } else {
                    graph.parents[directory.id] = child;
                }
                continue;
            }
            if (target == active_inodes_.end() || !target->second.directory) {
                continue;
            }

            auto& edges = graph.children[directory.id];
            if (std::find(edges.begin(), edges.end(), child) == edges.end()) {
                edges.push_back(child);
            }
            const std::uint32_t count = ++graph.parent_count[child];
            if (count == 2) {
                add(FindingCode::directory_multiple_parents, Severity::error,
                    offset, kHole, child,
                    "directory has more than one non-dot parent link");
            }
        }
    }

    void audit_directories(
        std::unordered_map<std::uint32_t, InodeRecord>& active_inodes,
        const TreeWalk& longfile_tree) {
        active_inodes_ = std::move(active_inodes);
        DirectoryGraph graph;
        for (auto& entry : active_inodes_) {
            if (entry.second.directory) {
                audit_directory(entry.second, longfile_tree, graph);
            }
        }
        check_child_cycles(graph.children);
        check_parent_cycles(graph.parents);
    }

    void check_child_cycles(
        const std::unordered_map<std::uint32_t,
                                 std::vector<std::uint32_t>>& graph) {
        std::unordered_map<std::uint32_t, int> color;
        struct Frame {
            std::uint32_t node;
            std::size_t next;
        };
        for (const auto& start : graph) {
            if (color[start.first] != 0) {
                continue;
            }
            std::vector<Frame> stack;
            stack.push_back({start.first, 0});
            color[start.first] = 1;
            while (!stack.empty()) {
                Frame& frame = stack.back();
                auto it = graph.find(frame.node);
                if (it == graph.end() || frame.next >= it->second.size()) {
                    color[frame.node] = 2;
                    stack.pop_back();
                    continue;
                }
                const std::uint32_t child = it->second[frame.next++];
                const int state = color[child];
                if (state == 1) {
                    add(FindingCode::directory_cycle, Severity::error, 0, kHole,
                        child, "directory hardlink graph contains a cycle");
                } else if (state == 0) {
                    color[child] = 1;
                    stack.push_back({child, 0});
                }
            }
        }
    }

    void check_parent_cycles(
        const std::unordered_map<std::uint32_t, std::uint32_t>& parents) {
        std::unordered_set<std::uint32_t> done;
        for (const auto& start : parents) {
            if (done.find(start.first) != done.end()) {
                continue;
            }
            std::unordered_map<std::uint32_t, std::size_t> position;
            std::vector<std::uint32_t> path;
            std::uint32_t current = start.first;
            while (done.find(current) == done.end()) {
                auto found = position.find(current);
                if (found != position.end()) {
                    add(FindingCode::directory_cycle, Severity::error, 0, kHole,
                        current, "dot-dot parent chain contains a cycle");
                    break;
                }
                position[current] = path.size();
                path.push_back(current);
                auto parent = parents.find(current);
                if (parent == parents.end()) {
                    break;
                }
                if (parent->second == current) {
                    if (current != kRootInode) {
                        add(FindingCode::directory_cycle, Severity::error, 0,
                            kHole, current,
                            "non-root directory is its own parent");
                    }
                    break;
                }
                current = parent->second;
            }
            done.insert(path.begin(), path.end());
        }
    }

    const std::uint8_t* image_ = nullptr;
    std::size_t size_ = 0;
    AuditOptions options_;
    AuditReport report_;
    SuperblockInfo superblock_;
    std::uint32_t block_size_ = 0;
    std::uint32_t ptrs_per_block_ = 0;
    std::uint32_t block_shift_ = 0;
    std::uint64_t backup_offset_ = 0;
    std::uint64_t visited_ = 0;
    std::unordered_map<std::uint32_t, Owner> owners_;
    TreeWalk bitmap_tree_;
    std::unordered_map<std::uint32_t, InodeRecord> active_inodes_;
};

}  // namespace

AuditReport audit_image(const std::uint8_t* data, std::size_t size,
                        const AuditOptions& options) {
    Auditor auditor(data, size, options);
    return auditor.run();
}

AuditReport audit_image(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options) {
    return audit_image(image.data(), image.size(), options);
}

AuditReport audit_file(const std::string& path, const AuditOptions& options) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        AuditReport report;
        report.findings.push_back(
            Finding{FindingCode::io_error, Severity::error, 0, kHole, 0,
                    "cannot open image file"});
        return report;
    }
    const std::streamoff end = input.tellg();
    if (end < 0) {
        AuditReport report;
        report.findings.push_back(
            Finding{FindingCode::io_error, Severity::error, 0, kHole, 0,
                    "cannot determine image size"});
        return report;
    }
    const auto length = static_cast<std::uint64_t>(end);
    if (length > std::numeric_limits<std::size_t>::max()) {
        AuditReport report;
        report.findings.push_back(
            Finding{FindingCode::io_error, Severity::error, 0, kHole, 0,
                    "image is too large for this address space"});
        return report;
    }
    std::vector<std::uint8_t> image;
    try {
        image.resize(static_cast<std::size_t>(length));
    } catch (const std::bad_alloc&) {
        AuditReport report;
        report.findings.push_back(
            Finding{FindingCode::io_error, Severity::error, 0, kHole, 0,
                    "cannot allocate image buffer"});
        return report;
    }
    input.seekg(0, std::ios::beg);
    if (!image.empty() &&
        !input.read(reinterpret_cast<char*>(image.data()),
                    static_cast<std::streamsize>(image.size()))) {
        AuditReport report;
        report.findings.push_back(
            Finding{FindingCode::io_error, Severity::error, 0, kHole, 0,
                    "cannot read image file"});
        return report;
    }
    return audit_image(image, options);
}

}  // namespace qnx6
