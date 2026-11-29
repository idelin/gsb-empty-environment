#pragma once

#include "ext4_htree_audit/crc32c.hpp"
#include "ext4_htree_audit/dirhash.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ext4_htree_audit {

using DirectoryBlock = std::vector<std::uint8_t>;

struct DirectoryImage {
    std::uint32_t block_size = 0;
    std::vector<DirectoryBlock> blocks;
};

struct DirectoryMetadata {
    std::array<std::uint8_t, 16> uuid{};
    std::uint32_t dir_ino = 0;
    std::uint32_t dir_gen = 0;
    HashSeed hash_seed{};
    bool has_metadata_csum = false;
};

struct AuditOptions {
    // Number of non-zero slack bytes tolerated before REC_LEN_HIDDEN_PAYLOAD
    // is emitted. A structurally plausible fake dirent is always emitted.
    std::size_t max_slack_payload_bytes = 0;
    bool detect_fake_slack_entries = true;
};

enum class DiagnosticCode {
    INVALID_BLOCK_SIZE,
    INVALID_BLOCK_LAYOUT,
    DX_ROOT_DOT_INVALID,
    DX_ROOT_DOTDOT_INVALID,
    DX_ROOT_INFO_INVALID,
    DX_COUNT_INVALID,
    DX_LIMIT_INVALID,
    DX_ENTRY_TABLE_OVERFLOW,
    DX_NODE_FAKE_INVALID,
    DX_CHECKSUM_MISMATCH,
    DX_HASH_ORDER,
    DX_BLOCK_OUT_OF_RANGE,
    DX_INDEX_LOOP,
    DX_DAG_ALIAS,
    ORPHAN_BLOCK,
    DIRENT_TAIL_INVALID,
    DIRENT_TAIL_CHECKSUM_MISMATCH,
    DIRENT_REC_LEN_INVALID,
    DIRENT_FILE_TYPE_INVALID,
    DIRENT_NAME_INVALID,
    REC_LEN_HIDDEN_PAYLOAD,
    LEAF_HASH_RANGE_MISMATCH,
    DUPLICATE_NAME
};

[[nodiscard]] const char* diagnostic_code_name(DiagnosticCode code) noexcept;

struct Diagnostic {
    DiagnosticCode code = DiagnosticCode::INVALID_BLOCK_LAYOUT;
    std::size_t block_index = 0;
    std::size_t offset = 0;
    std::string detail;
};

struct ActiveDirectoryEntry {
    std::size_t block_index = 0;
    std::size_t offset = 0;
    std::uint32_t inode = 0;
    std::uint8_t file_type = 0;
    std::string name;
    std::uint32_t hash = 0;
    std::uint32_t minor_hash = 0;
    std::uint32_t hash_min = 0;
    std::uint32_t hash_max = 0;
};

struct AuditReport {
    std::vector<Diagnostic> diagnostics;
    std::vector<ActiveDirectoryEntry> entries;
    std::vector<std::uint32_t> leaf_blocks;
    std::vector<std::uint32_t> index_blocks;
    std::size_t orphan_block_count = 0;

    [[nodiscard]] bool ok() const noexcept { return diagnostics.empty(); }

    [[nodiscard]] bool has(DiagnosticCode code) const noexcept;

    [[nodiscard]] const Diagnostic* first(DiagnosticCode code) const noexcept;

    [[nodiscard]] std::size_t count(DiagnosticCode code) const noexcept;
};

// Audits a directory logical-block stream. Block zero must contain dx_root;
// other linked blocks are dx_node or leaf blocks according to tree depth.
[[nodiscard]] AuditReport audit_directory(
    const DirectoryImage& image,
    const DirectoryMetadata& metadata,
    const AuditOptions& options = {});

// Convenience overload for one contiguous directory-data stream. `size`
// must be a multiple of `block_size`.
[[nodiscard]] AuditReport audit_directory(
    const std::uint8_t* image,
    std::size_t size,
    std::uint32_t block_size,
    const DirectoryMetadata& metadata,
    const AuditOptions& options = {});

// Builds ext4's directory-block checksum seed:
// crc32c_ext4(crc32c_ext4(~0, uuid), dir_ino) followed by dir_gen.
[[nodiscard]] std::uint32_t directory_checksum_seed(
    const std::array<std::uint8_t, 16>& uuid,
    std::uint32_t dir_ino,
    std::uint32_t dir_gen) noexcept;

}  // namespace ext4_htree_audit
