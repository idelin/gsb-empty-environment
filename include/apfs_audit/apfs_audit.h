#ifndef APFS_AUDIT_APFS_AUDIT_H
#define APFS_AUDIT_APFS_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace apfs_audit {

constexpr std::uint32_t kNxsbMagic = 0x4253584eU;
constexpr std::uint32_t kApsbMagic = 0x42535041U;

enum class ErrorCode : std::uint32_t {
    invalid_argument = 0,
    image_too_small,
    invalid_block_size,
    invalid_image_bounds,
    invalid_magic,
    checksum_mismatch,
    invalid_xid,
    checkpoint_range_invalid,
    checkpoint_overlap,
    block_out_of_range,
    protected_block_mapping,
    omap_missing,
    omap_invalid,
    btree_invalid,
    btree_depth_exceeded,
    btree_level_invalid,
    btree_cycle,
    btree_toc_invalid,
    btree_key_order_invalid,
    omap_mapping_missing,
    volume_invalid,
    encryption_state_invalid,
    snapshot_invalid,
    snapshot_reference_invalid,
    snapshot_xid_invalid,
    limit_exceeded
};

const char* error_code_name(ErrorCode code) noexcept;

struct Limits {
    std::uint32_t max_btree_depth = 32;
    std::uint32_t max_filesystems = 100;
    std::uint64_t max_btree_nodes = 100000;
    std::uint64_t max_omap_mappings = 1000000;
    std::uint64_t max_snapshots = 100000;
};

struct Issue {
    ErrorCode code = ErrorCode::invalid_argument;
    std::uint64_t block = 0;
    std::uint64_t oid = 0;
    std::string detail;
};

struct Report {
    std::vector<Issue> issues;
    std::uint64_t blocks_verified = 0;
    std::uint64_t btree_nodes_checked = 0;
    std::uint64_t omap_mappings_checked = 0;
    std::uint64_t volumes_checked = 0;
    std::uint64_t snapshots_checked = 0;
    std::uint64_t snapshot_references_checked = 0;

    bool ok() const noexcept { return issues.empty(); }
};

std::uint64_t fletcher64(const std::uint8_t* data, std::size_t size) noexcept;

Report audit_apfs_image(const std::uint8_t* image, std::size_t image_size,
                        const Limits& limits = Limits{});

}  // namespace apfs_audit

#endif
