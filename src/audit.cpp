#include "ext4_htree_audit/audit.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ext4_htree_audit {
namespace {

constexpr std::size_t kDirEntryHeaderSize = 8U;
constexpr std::size_t kDirEntryTailSize = 12U;
constexpr std::size_t kDxTailSize = 8U;
constexpr std::size_t kDxEntrySize = 8U;
constexpr std::size_t kDxRootInfoOffset = 24U;
constexpr std::size_t kDxRootEntriesOffset = 32U;
constexpr std::size_t kDxNodeEntriesOffset = 8U;
constexpr std::uint16_t kDirEntryTailMagic = 0xde00U;
constexpr std::uint32_t kHashVersionTea = 2U;

std::uint16_t read_le16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data[1]) << 8U));
}

std::uint32_t read_le32(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::array<std::uint8_t, 4> le32_bytes(std::uint32_t value) noexcept {
    return {static_cast<std::uint8_t>(value & 0xffU),
            static_cast<std::uint8_t>((value >> 8U) & 0xffU),
            static_cast<std::uint8_t>((value >> 16U) & 0xffU),
            static_cast<std::uint8_t>((value >> 24U) & 0xffU)};
}

bool is_power_of_two(std::uint32_t value) noexcept {
    return value != 0U && (value & (value - 1U)) == 0U;
}

std::size_t aligned_rec_len(std::uint8_t name_len) noexcept {
    return (kDirEntryHeaderSize + static_cast<std::size_t>(name_len) + 3U) &
           ~static_cast<std::size_t>(3U);
}

struct Bounds {
    std::uint32_t min = 0;
    std::uint32_t max = std::numeric_limits<std::uint32_t>::max();
};

Bounds intersect_bounds(Bounds lhs, Bounds rhs) noexcept {
    return Bounds{std::max(lhs.min, rhs.min), std::min(lhs.max, rhs.max)};
}

bool contains(Bounds bounds, std::uint32_t value) noexcept {
    return bounds.min <= value && value < bounds.max;
}

struct RouteBounds {
    Bounds root_major{};
    Bounds node_major{};
    Bounds node_minor{};
    bool has_nodes = false;
};

class Auditor {
public:
    Auditor(const DirectoryImage& image,
            const DirectoryMetadata& metadata,
            const AuditOptions& options)
        : image_(image),
          metadata_(metadata),
          options_(options),
          active_(image.blocks.size(), false),
          visited_(image.blocks.size(), false),
          referenced_(image.blocks.size(), false) {}

    AuditReport run() {
        if (!validate_image()) {
            return std::move(report_);
        }

        const std::uint32_t block_size = image_.block_size;
        active_[0] = true;
        visited_[0] = true;
        report_.index_blocks.push_back(0U);

        if (!validate_root(block_size)) {
            return std::move(report_);
        }

        const std::uint8_t indirect_levels =
            image_.blocks[0][kDxRootInfoOffset + 6U];
        RouteBounds root_route{};
        walk_index(0U, kDxRootEntriesOffset, 0U, indirect_levels,
                   root_route);
        collect_orphans();
        return std::move(report_);
    }

private:
    bool validate_image() {
        const std::uint32_t block_size = image_.block_size;
        if (block_size < 1024U || block_size > 65536U ||
            !is_power_of_two(block_size)) {
            add(DiagnosticCode::INVALID_BLOCK_SIZE, 0U, 0U,
                "block_size must be a power of two in [1024, 65536]");
            return false;
        }
        if (image_.blocks.empty()) {
            add(DiagnosticCode::INVALID_BLOCK_LAYOUT, 0U, 0U,
                "directory block stream is empty");
            return false;
        }
        for (std::size_t index = 0; index < image_.blocks.size(); ++index) {
            if (image_.blocks[index].size() !=
                static_cast<std::size_t>(block_size)) {
                add(DiagnosticCode::INVALID_BLOCK_LAYOUT, index, 0U,
                    "logical block length differs from block_size");
                return false;
            }
        }
        return true;
    }

    bool validate_root(std::uint32_t block_size) {
        const DirectoryBlock& root = image_.blocks[0];

        if (read_le16(root.data() + 4U) != 12U || root[6U] != 1U) {
            add(DiagnosticCode::DX_ROOT_DOT_INVALID, 0U, 0U,
                "dx_root dot must have rec_len 12 and name_len 1");
        }

        const auto dotdot_rec_len = static_cast<std::uint32_t>(
            block_size - static_cast<std::uint32_t>(kDirEntryTailSize + 0U));
        if (read_le16(root.data() + 12U + 4U) != dotdot_rec_len ||
            root[12U + 6U] != 2U) {
            add(DiagnosticCode::DX_ROOT_DOTDOT_INVALID, 0U, 12U,
                "dx_root dotdot must span the rest of block zero");
        }

        const std::uint32_t reserved =
            read_le32(root.data() + kDxRootInfoOffset);
        const std::uint8_t hash_version =
            root[kDxRootInfoOffset + 4U];
        const std::uint8_t info_length =
            root[kDxRootInfoOffset + 5U];
        const std::uint8_t indirect_levels =
            root[kDxRootInfoOffset + 6U];
        const std::uint8_t unused_flags =
            root[kDxRootInfoOffset + 7U];

        if (reserved != 0U || hash_version != kHashVersionTea ||
            info_length != 8U || indirect_levels > 2U ||
            unused_flags != 0U) {
            add(DiagnosticCode::DX_ROOT_INFO_INVALID, 0U,
                kDxRootInfoOffset,
                "dx_root_info must be reserved=0, TEA/version=2, "
                "info_length=8, indirect_levels<=2, flags=0");
            return false;
        }

        const std::size_t tail_offset =
            static_cast<std::size_t>(block_size) - kDxTailSize;
        std::uint16_t limit = 0;
        std::uint16_t count = 0;
        if (!read_count_limit(0U, kDxRootEntriesOffset, tail_offset,
                              limit, count)) {
            return false;
        }

        verify_dx_checksum(0U, kDxRootEntriesOffset, count);
        return true;
    }

    bool read_count_limit(std::size_t block_index,
                          std::size_t entries_offset,
                          std::size_t tail_offset,
                          std::uint16_t& limit,
                          std::uint16_t& count) {
        const DirectoryBlock& block = image_.blocks[block_index];
        limit = read_le16(block.data() + entries_offset);
        count = read_le16(block.data() + entries_offset + 2U);

        const std::size_t capacity =
            (tail_offset - entries_offset) / kDxEntrySize;
        if (limit == 0U || static_cast<std::size_t>(limit) > capacity) {
            add(DiagnosticCode::DX_LIMIT_INVALID, block_index,
                entries_offset,
                "dx_countlimit.limit exceeds the tail-bounded capacity");
            return false;
        }
        if (count == 0U || count > limit) {
            add(DiagnosticCode::DX_COUNT_INVALID, block_index,
                entries_offset + 2U,
                "dx_countlimit.count must satisfy 1 <= count <= limit");
            return false;
        }
        const std::size_t table_end =
            entries_offset + static_cast<std::size_t>(count) * kDxEntrySize;
        if (table_end > tail_offset) {
            add(DiagnosticCode::DX_ENTRY_TABLE_OVERFLOW, block_index,
                entries_offset,
                "dx_entry table overlaps the trailing dx_tail");
            return false;
        }
        return true;
    }

    void verify_dx_checksum(std::size_t block_index,
                            std::size_t entries_offset,
                            std::uint16_t count) {
        if (!metadata_.has_metadata_csum) {
            return;
        }
        const DirectoryBlock& block = image_.blocks[block_index];
        const std::size_t table_end =
            entries_offset + static_cast<std::size_t>(count) * kDxEntrySize;
        const std::size_t tail_offset = block.size() - kDxTailSize;
        const std::uint32_t expected = read_le32(block.data() + tail_offset + 4U);
        const std::uint32_t seed = directory_checksum_seed(
            metadata_.uuid, metadata_.dir_ino, metadata_.dir_gen);
        std::uint32_t actual = crc32c_ext4(seed, block.data(), table_end);
        actual = crc32c_ext4(actual, block.data() + tail_offset, 4U);
        const std::array<std::uint8_t, 4> zero{};
        actual = crc32c_ext4(actual, zero.data(), zero.size());
        if (actual != expected) {
            add(DiagnosticCode::DX_CHECKSUM_MISMATCH, block_index,
                tail_offset + 4U,
                "dx_tail.dt_checksum does not match Castagnoli CRC32C");
        }
    }

    void walk_index(std::size_t block_index,
                    std::size_t entries_offset,
                    std::uint8_t depth,
                    std::uint8_t indirect_levels,
                    RouteBounds parent_route) {
        const DirectoryBlock& block = image_.blocks[block_index];
        const std::size_t tail_offset = block.size() - kDxTailSize;
        std::uint16_t limit = 0;
        std::uint16_t count = 0;
        if (!read_count_limit(block_index, entries_offset, tail_offset,
                              limit, count)) {
            return;
        }

        std::vector<std::uint32_t> keys(static_cast<std::size_t>(count), 0U);
        keys[0] = 0U;
        for (std::size_t index = 1; index < keys.size(); ++index) {
            keys[index] = read_le32(
                block.data() + entries_offset + index * kDxEntrySize);
            const std::uint32_t previous = keys[index - 1U];
            if (keys[index] < previous) {
                add(DiagnosticCode::DX_HASH_ORDER, block_index,
                    entries_offset + index * kDxEntrySize,
                    "dx_entry hash keys must be non-decreasing");
            } else if ((keys[index] & ~1U) < (previous & ~1U)) {
                add(DiagnosticCode::DX_HASH_ORDER, block_index,
                    entries_offset + index * kDxEntrySize,
                    "normalized collision-group hashes must be non-decreasing");
            }
        }

        for (std::size_t index = 0; index < keys.size(); ++index) {
            const std::uint32_t base = keys[index] & ~1U;
            std::size_t group_end = index + 1U;
            while (group_end < keys.size() &&
                   (keys[group_end] & ~1U) == base) {
                ++group_end;
            }
            const std::uint32_t upper =
                group_end < keys.size()
                    ? (keys[group_end] & ~1U)
                    : std::numeric_limits<std::uint32_t>::max();
            const Bounds local{base, upper};

            RouteBounds child_route = parent_route;
            if (depth == 0U) {
                child_route.root_major =
                    intersect_bounds(parent_route.root_major, local);
            } else {
                child_route.has_nodes = true;
                child_route.node_major =
                    intersect_bounds(parent_route.node_major, local);
                child_route.node_minor =
                    intersect_bounds(parent_route.node_minor, local);
            }

            const std::size_t entry_offset =
                entries_offset + index * kDxEntrySize;
            const std::uint32_t child_block =
                read_le32(block.data() + entry_offset + 4U);

            if (static_cast<std::size_t>(child_block) >= image_.blocks.size()) {
                add(DiagnosticCode::DX_BLOCK_OUT_OF_RANGE, block_index,
                    entry_offset + 4U,
                    "dx_entry.block is outside the directory block stream");
                continue;
            }
            referenced_[child_block] = true;

            if (active_[child_block]) {
                add(DiagnosticCode::DX_INDEX_LOOP, block_index,
                    entry_offset + 4U,
                    "dx_entry.block points to an ancestor index block");
                continue;
            }
            if (visited_[child_block]) {
                add(DiagnosticCode::DX_DAG_ALIAS, block_index,
                    entry_offset + 4U,
                    "dx_entry.block has more than one parent");
                continue;
            }

            active_[child_block] = true;
            visited_[child_block] = true;
            if (depth < indirect_levels) {
                report_.index_blocks.push_back(child_block);
                if (!validate_node(child_block)) {
                    active_[child_block] = false;
                    continue;
                }
                walk_index(child_block, kDxNodeEntriesOffset,
                           static_cast<std::uint8_t>(depth + 1U),
                           indirect_levels, child_route);
            } else {
                audit_leaf(child_block, child_route);
            }
            active_[child_block] = false;
        }
    }

    bool validate_node(std::size_t block_index) {
        const DirectoryBlock& block = image_.blocks[block_index];
        const std::uint32_t block_size = image_.block_size;
        const std::uint16_t expected_rec_len =
            block_size > 0xffffU ? 0xffffU
                                 : static_cast<std::uint16_t>(block_size);
        const std::uint16_t actual_rec_len = read_le16(block.data() + 4U);
        const bool rec_len_ok =
            actual_rec_len == expected_rec_len ||
            (block_size == 65536U && actual_rec_len == 0U);
        if (read_le32(block.data()) != 0U ||
            !rec_len_ok ||
            block[6U] != 0U || block[7U] != 0U) {
            add(DiagnosticCode::DX_NODE_FAKE_INVALID, block_index, 0U,
                "dx_node fake dirent must be empty and span the block");
            return false;
        }

        const std::size_t tail_offset = block.size() - kDxTailSize;
        std::uint16_t limit = 0;
        std::uint16_t count = 0;
        if (!read_count_limit(block_index, kDxNodeEntriesOffset,
                              tail_offset, limit, count)) {
            return false;
        }
        verify_dx_checksum(block_index, kDxNodeEntriesOffset, count);
        return true;
    }

    void audit_leaf(std::size_t block_index, const RouteBounds& route) {
        report_.leaf_blocks.push_back(static_cast<std::uint32_t>(block_index));
        const DirectoryBlock& block = image_.blocks[block_index];
        const std::size_t leaf_end = block.size() - kDirEntryTailSize;
        validate_leaf_tail(block_index, block, leaf_end);

        std::size_t offset = 0U;
        while (offset < leaf_end) {
            if (offset + kDirEntryHeaderSize > leaf_end) {
                add(DiagnosticCode::DIRENT_REC_LEN_INVALID, block_index,
                    offset,
                    "remaining leaf bytes cannot hold a dirent header");
                return;
            }

            const std::uint32_t inode = read_le32(block.data() + offset);
            const std::uint16_t rec_len =
                read_le16(block.data() + offset + 4U);
            const std::uint8_t name_len = block[offset + 6U];
            const std::uint8_t file_type = block[offset + 7U];
            const std::size_t minimum = aligned_rec_len(name_len);

            if (rec_len == 0U ||
                (static_cast<std::size_t>(rec_len) & 3U) != 0U ||
                static_cast<std::size_t>(rec_len) < minimum ||
                static_cast<std::size_t>(rec_len) > leaf_end - offset) {
                add(DiagnosticCode::DIRENT_REC_LEN_INVALID, block_index,
                    offset,
                    "dirent rec_len must be aligned, cover its name, and "
                    "stay inside the leaf region");
                return;
            }

            const std::size_t entry_end =
                offset + static_cast<std::size_t>(rec_len);
            if (inode != 0U) {
                audit_active_entry(block_index, block, offset, inode,
                                   file_type, name_len, route);
            }
            audit_slack(block_index, block, offset,
                        offset + minimum, entry_end);
            offset = entry_end;
        }
    }

    void validate_leaf_tail(std::size_t block_index,
                            const DirectoryBlock& block,
                            std::size_t leaf_end) {
        const std::uint32_t reserved = read_le32(block.data() + leaf_end);
        const std::uint16_t rec_len =
            read_le16(block.data() + leaf_end + 4U);
        const std::uint16_t reserved_name_len =
            read_le16(block.data() + leaf_end + 6U);
        if (reserved != 0U || rec_len != 12U ||
            reserved_name_len != kDirEntryTailMagic) {
            add(DiagnosticCode::DIRENT_TAIL_INVALID, block_index, leaf_end,
                "ext4_dir_entry_tail fields are invalid");
        }

        if (!metadata_.has_metadata_csum) {
            return;
        }
        const std::uint32_t expected =
            read_le32(block.data() + leaf_end + 8U);
        const std::uint32_t seed = directory_checksum_seed(
            metadata_.uuid, metadata_.dir_ino, metadata_.dir_gen);
        const std::uint32_t actual =
            crc32c_ext4(seed, block.data(), leaf_end);
        if (actual != expected) {
            add(DiagnosticCode::DIRENT_TAIL_CHECKSUM_MISMATCH,
                block_index, leaf_end + 8U,
                "ext4_dir_entry_tail.det_checksum does not match CRC32C");
        }
    }

    void audit_active_entry(std::size_t block_index,
                            const DirectoryBlock& block,
                            std::size_t offset,
                            std::uint32_t inode,
                            std::uint8_t file_type,
                            std::uint8_t name_len,
                            const RouteBounds& route) {
        if (file_type < 1U || file_type > 7U) {
            add(DiagnosticCode::DIRENT_FILE_TYPE_INVALID, block_index,
                offset + 7U, "active dirent file_type must be in [1, 7]");
        }

        const char* name_data =
            reinterpret_cast<const char*>(block.data() + offset + 8U);
        const std::string_view name(name_data,
                                    static_cast<std::size_t>(name_len));
        bool bad_name = name.empty() ||
                        name.find('\0') != std::string_view::npos ||
                        name.find('/') != std::string_view::npos;
        if (bad_name) {
            add(DiagnosticCode::DIRENT_NAME_INVALID, block_index,
                offset + 8U,
                "active dirent name must be non-empty and contain no NUL or /");
        }

        const DirectoryHash hash = dir_hash_tea(name, metadata_.hash_seed);
        const bool major_in_root = contains(route.root_major, hash.hash);
        const bool major_in_nodes =
            !route.has_nodes || contains(route.node_major, hash.hash);
        const bool minor_in_nodes =
            route.has_nodes && contains(route.node_minor, hash.minor_hash);
        if (!contains(route.root_major, hash.hash) ||
            (route.has_nodes && !major_in_nodes && !minor_in_nodes)) {
            add(DiagnosticCode::LEAF_HASH_RANGE_MISMATCH, block_index,
                offset,
                "TEA directory hash is outside the leaf route interval");
        }
        const Bounds route_major =
            (route.has_nodes && major_in_nodes && major_in_root)
                ? intersect_bounds(route.root_major, route.node_major)
                : route.root_major;

        ActiveDirectoryEntry entry;
        entry.block_index = block_index;
        entry.offset = offset;
        entry.inode = inode;
        entry.file_type = file_type;
        entry.name.assign(name);
        entry.hash = hash.hash;
        entry.minor_hash = hash.minor_hash;
        entry.hash_min = route_major.min;
        entry.hash_max = route_major.max;

        const auto duplicate = seen_names_.find(entry.name);
        if (duplicate != seen_names_.end()) {
            add(DiagnosticCode::DUPLICATE_NAME, block_index, offset,
                "duplicate active name; first seen at block " +
                    std::to_string(duplicate->second.first) + " offset " +
                    std::to_string(duplicate->second.second));
        } else {
            seen_names_.emplace(entry.name,
                                std::make_pair(block_index, offset));
        }
        report_.entries.push_back(std::move(entry));
    }

    void audit_slack(std::size_t block_index,
                     const DirectoryBlock& block,
                     std::size_t entry_offset,
                     std::size_t slack_begin,
                     std::size_t slack_end) {
        if (slack_begin >= slack_end) {
            return;
        }

        std::size_t nonzero = 0U;
        for (std::size_t index = slack_begin; index < slack_end; ++index) {
            if (block[index] != 0U) {
                ++nonzero;
            }
        }

        std::size_t fake_offset = slack_begin;
        bool fake_entry = false;
        if (options_.detect_fake_slack_entries) {
            for (std::size_t index = slack_begin;
                 index + kDirEntryHeaderSize <= slack_end; index += 4U) {
                const std::uint32_t inode = read_le32(block.data() + index);
                const std::uint16_t rec_len =
                    read_le16(block.data() + index + 4U);
                const std::uint8_t name_len = block[index + 6U];
                const std::uint8_t file_type = block[index + 7U];
                const std::size_t minimum = aligned_rec_len(name_len);
                const bool nonzero_header =
                    inode != 0U || rec_len != 0U ||
                    name_len != 0U || file_type != 0U;
                if (nonzero_header &&
                    static_cast<std::size_t>(rec_len) >= minimum &&
                    (static_cast<std::size_t>(rec_len) & 3U) == 0U &&
                    static_cast<std::size_t>(rec_len) <=
                        slack_end - index &&
                    file_type <= 7U) {
                    fake_entry = true;
                    fake_offset = index;
                    break;
                }
            }
        }

        if (fake_entry || nonzero > options_.max_slack_payload_bytes) {
            add(DiagnosticCode::REC_LEN_HIDDEN_PAYLOAD, block_index,
                fake_entry ? fake_offset : slack_begin,
                "non-zero hidden payload in dirent slack space "
                "(entry_offset=" + std::to_string(entry_offset) +
                    ", slack_bytes=" + std::to_string(slack_end - slack_begin) +
                    ", non_zero=" + std::to_string(nonzero) +
                    (fake_entry ? ", fake_dirent=true" : "") + ")");
        }
    }

    void collect_orphans() {
        for (std::size_t index = 1U; index < image_.blocks.size(); ++index) {
            if (!referenced_[index]) {
                ++report_.orphan_block_count;
                add(DiagnosticCode::ORPHAN_BLOCK, index, 0U,
                    "logical block is not referenced by the HTree");
            }
        }
    }

    void add(DiagnosticCode code,
             std::size_t block_index,
             std::size_t offset,
             std::string detail) {
        report_.diagnostics.push_back(
            Diagnostic{code, block_index, offset, std::move(detail)});
    }

    const DirectoryImage& image_;
    const DirectoryMetadata& metadata_;
    const AuditOptions& options_;
    AuditReport report_;
    std::vector<bool> active_;
    std::vector<bool> visited_;
    std::vector<bool> referenced_;
    std::map<std::string, std::pair<std::size_t, std::size_t>> seen_names_;
};

}  // namespace

const char* diagnostic_code_name(DiagnosticCode code) noexcept {
    switch (code) {
        case DiagnosticCode::INVALID_BLOCK_SIZE:
            return "INVALID_BLOCK_SIZE";
        case DiagnosticCode::INVALID_BLOCK_LAYOUT:
            return "INVALID_BLOCK_LAYOUT";
        case DiagnosticCode::DX_ROOT_DOT_INVALID:
            return "DX_ROOT_DOT_INVALID";
        case DiagnosticCode::DX_ROOT_DOTDOT_INVALID:
            return "DX_ROOT_DOTDOT_INVALID";
        case DiagnosticCode::DX_ROOT_INFO_INVALID:
            return "DX_ROOT_INFO_INVALID";
        case DiagnosticCode::DX_COUNT_INVALID:
            return "DX_COUNT_INVALID";
        case DiagnosticCode::DX_LIMIT_INVALID:
            return "DX_LIMIT_INVALID";
        case DiagnosticCode::DX_ENTRY_TABLE_OVERFLOW:
            return "DX_ENTRY_TABLE_OVERFLOW";
        case DiagnosticCode::DX_NODE_FAKE_INVALID:
            return "DX_NODE_FAKE_INVALID";
        case DiagnosticCode::DX_CHECKSUM_MISMATCH:
            return "DX_CHECKSUM_MISMATCH";
        case DiagnosticCode::DX_HASH_ORDER:
            return "DX_HASH_ORDER";
        case DiagnosticCode::DX_BLOCK_OUT_OF_RANGE:
            return "DX_BLOCK_OUT_OF_RANGE";
        case DiagnosticCode::DX_INDEX_LOOP:
            return "DX_INDEX_LOOP";
        case DiagnosticCode::DX_DAG_ALIAS:
            return "DX_DAG_ALIAS";
        case DiagnosticCode::ORPHAN_BLOCK:
            return "ORPHAN_BLOCK";
        case DiagnosticCode::DIRENT_TAIL_INVALID:
            return "DIRENT_TAIL_INVALID";
        case DiagnosticCode::DIRENT_TAIL_CHECKSUM_MISMATCH:
            return "DIRENT_TAIL_CHECKSUM_MISMATCH";
        case DiagnosticCode::DIRENT_REC_LEN_INVALID:
            return "DIRENT_REC_LEN_INVALID";
        case DiagnosticCode::DIRENT_FILE_TYPE_INVALID:
            return "DIRENT_FILE_TYPE_INVALID";
        case DiagnosticCode::DIRENT_NAME_INVALID:
            return "DIRENT_NAME_INVALID";
        case DiagnosticCode::REC_LEN_HIDDEN_PAYLOAD:
            return "REC_LEN_HIDDEN_PAYLOAD";
        case DiagnosticCode::LEAF_HASH_RANGE_MISMATCH:
            return "LEAF_HASH_RANGE_MISMATCH";
        case DiagnosticCode::DUPLICATE_NAME:
            return "DUPLICATE_NAME";
    }
    return "UNKNOWN_DIAGNOSTIC";
}

bool AuditReport::has(DiagnosticCode code) const noexcept {
    return first(code) != nullptr;
}

const Diagnostic* AuditReport::first(DiagnosticCode code) const noexcept {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.code == code) {
            return &diagnostic;
        }
    }
    return nullptr;
}

std::size_t AuditReport::count(DiagnosticCode code) const noexcept {
    std::size_t result = 0U;
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.code == code) {
            ++result;
        }
    }
    return result;
}

std::uint32_t directory_checksum_seed(
    const std::array<std::uint8_t, 16>& uuid,
    std::uint32_t dir_ino,
    std::uint32_t dir_gen) noexcept {
    std::uint32_t crc = crc32c_ext4(0xffffffffU, uuid.data(), uuid.size());
    const std::array<std::uint8_t, 4> ino = le32_bytes(dir_ino);
    crc = crc32c_ext4(crc, ino.data(), ino.size());
    const std::array<std::uint8_t, 4> generation = le32_bytes(dir_gen);
    crc = crc32c_ext4(crc, generation.data(), generation.size());
    return crc;
}

AuditReport audit_directory(const DirectoryImage& image,
                            const DirectoryMetadata& metadata,
                            const AuditOptions& options) {
    return Auditor(image, metadata, options).run();
}

AuditReport audit_directory(const std::uint8_t* image,
                            std::size_t size,
                            std::uint32_t block_size,
                            const DirectoryMetadata& metadata,
                            const AuditOptions& options) {
    AuditReport report;
    if (block_size < 1024U || block_size > 65536U ||
        !is_power_of_two(block_size)) {
        report.diagnostics.push_back(
            Diagnostic{DiagnosticCode::INVALID_BLOCK_SIZE, 0U, 0U,
                       "block_size must be a power of two in [1024, 65536]"});
        return report;
    }
    if (image == nullptr && size != 0U) {
        report.diagnostics.push_back(
            Diagnostic{DiagnosticCode::INVALID_BLOCK_LAYOUT, 0U, 0U,
                       "directory image pointer is null"});
        return report;
    }
    if (size % static_cast<std::size_t>(block_size) != 0U) {
        report.diagnostics.push_back(
            Diagnostic{DiagnosticCode::INVALID_BLOCK_LAYOUT, 0U, 0U,
                       "contiguous image size is not a multiple of block_size"});
        return report;
    }

    DirectoryImage blocks;
    blocks.block_size = block_size;
    const std::size_t block_count =
        size / static_cast<std::size_t>(block_size);
    blocks.blocks.reserve(block_count);
    for (std::size_t index = 0; index < block_count; ++index) {
        DirectoryBlock block(static_cast<std::size_t>(block_size));
        std::memcpy(block.data(),
                    image + index * static_cast<std::size_t>(block_size),
                    block.size());
        blocks.blocks.push_back(std::move(block));
    }
    return audit_directory(blocks, metadata, options);
}

}  // namespace ext4_htree_audit
