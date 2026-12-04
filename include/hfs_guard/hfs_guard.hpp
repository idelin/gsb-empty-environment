#ifndef HFS_GUARD_HFS_GUARD_HPP
#define HFS_GUARD_HFS_GUARD_HPP

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace hfs_guard {

enum class Severity : std::uint8_t {
    warning = 0,
    error = 1,
};

enum class TreeKind : std::uint8_t {
    none = 0,
    volume_header,
    catalog,
    extents_overflow,
};

enum class ViolationCode : std::uint16_t {
    none = 0,

    io_error,
    image_truncated,
    volume_signature_invalid,
    volume_version_invalid,
    volume_geometry_invalid,
    volume_header_out_of_range,
    volume_header_mismatch,

    btree_header_invalid,
    btree_node_out_of_range,
    btree_node_kind_invalid,
    btree_height_invalid,
    btree_record_count_invalid,
    btree_record_offset_invalid,
    btree_record_overlap,
    btree_node_link_invalid,
    btree_node_link_cycle,
    btree_link_mismatch,
    btree_index_cycle,
    btree_index_multi_parent,
    btree_record_malformed,
    btree_record_count_mismatch,

    fork_extent_invalid,
    fork_extent_wrap,
    fork_extent_out_of_range,
    fork_block_count_mismatch,
    extent_overflow_invalid,
    extent_alias,

    catalog_record_malformed,
    catalog_thread_mismatch,
    cnid_invalid,
    cnid_cycle,

    resource_limit,
};

constexpr std::uint32_t kNoNode = std::numeric_limits<std::uint32_t>::max();
constexpr std::uint16_t kNoRecord = std::numeric_limits<std::uint16_t>::max();

struct Violation {
    ViolationCode code = ViolationCode::none;
    Severity severity = Severity::error;
    TreeKind tree = TreeKind::none;
    std::uint64_t offset = 0;
    std::uint32_t node = kNoNode;
    std::uint16_t record = kNoRecord;
    std::string detail;
};

struct ScanOptions {
    bool require_alternate_volume_header = true;
    bool check_extent_aliases = true;
    bool check_cnid_cycles = true;
    std::size_t max_findings = 10000;
    std::size_t max_btree_nodes = 1000000;
};

struct ScanResult {
    std::vector<Violation> violations;
    std::uint64_t image_size = 0;
    std::uint32_t block_size = 0;
    std::uint32_t total_blocks = 0;

    bool clean() const noexcept { return violations.empty(); }
    bool has_errors() const noexcept;
    const Violation* first(ViolationCode code) const noexcept;
};

const char* to_string(ViolationCode code) noexcept;
const char* to_string(TreeKind tree) noexcept;

class Scanner {
public:
    explicit Scanner(ScanOptions options = {});

    ScanResult scan(const std::vector<std::uint8_t>& image) const;
    ScanResult scan(const std::uint8_t* data, std::size_t size) const;
    ScanResult scan_file(const std::string& path) const;

private:
    ScanOptions options_;
};

ScanResult scan(const std::vector<std::uint8_t>& image,
                const ScanOptions& options = {});
ScanResult scan(const std::uint8_t* data, std::size_t size,
                const ScanOptions& options = {});
ScanResult scan_file(const std::string& path,
                     const ScanOptions& options = {});

} // namespace hfs_guard

#endif
