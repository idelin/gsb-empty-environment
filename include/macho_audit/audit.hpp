#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace macho_audit {

inline constexpr std::uint32_t kGlobalArchitecture =
    std::numeric_limits<std::uint32_t>::max();

enum class Severity : std::uint8_t {
    error,
    warning,
};

enum class IssueCode : std::uint32_t {
    invalid_input,
    fat_header_truncated,
    fat_architecture_count_invalid,
    fat_architecture_table_truncated,
    fat_slice_out_of_bounds,
    fat_slice_alignment_invalid,
    fat_slice_overlap,
    fat_duplicate_architecture,
    fat_architecture_mismatch,
    mach_header_truncated,
    mach_magic_invalid,
    mach_load_commands_out_of_bounds,
    load_command_truncated,
    load_command_size_invalid,
    load_command_count_mismatch,
    segment_command_invalid,
    segment_out_of_bounds,
    segment_overlap,
    linkedit_missing,
    linkedit_duplicate,
    code_signature_missing,
    code_signature_duplicate,
    code_signature_invalid,
    code_signature_out_of_bounds,
    linkedit_excludes_code_signature,
    superblob_truncated,
    superblob_magic_invalid,
    superblob_length_invalid,
    superblob_index_invalid,
    blob_out_of_bounds,
    blob_header_invalid,
    blob_overlap,
    blob_type_duplicate,
    blob_magic_invalid,
    code_directory_missing,
    code_directory_invalid,
    code_directory_version_unsupported,
    code_directory_hash_unsupported,
    code_directory_page_size_invalid,
    code_directory_slot_bounds,
    code_directory_identifier_invalid,
    code_limit_mismatch,
    code_limit_unsigned_gap,
    code_slot_count_mismatch,
    page_hash_mismatch,
    special_slot_missing,
    special_hash_mismatch,
    special_slot_orphaned,
    hardened_flag_missing,
    kill_flag_missing,
    adhoc_signature,
    get_task_allow_enabled,
};

[[nodiscard]] const char* to_string(IssueCode code) noexcept;

struct Issue {
    IssueCode code{IssueCode::invalid_input};
    Severity severity{Severity::error};
    std::uint64_t offset{0};
    std::uint32_t architecture{kGlobalArchitecture};
    std::string detail;
};

struct ArchitectureReport {
    std::uint32_t cpu_type{0};
    std::uint32_t cpu_subtype{0};
    std::uint64_t file_offset{0};
    std::uint64_t file_size{0};
    bool fat_slice{false};
    bool header_parsed{false};
    bool signature_parsed{false};
    std::uint64_t signature_offset{0};
    std::uint64_t signature_size{0};
    std::uint64_t code_limit{0};
    std::uint32_t page_size{0};
    std::uint32_t code_slots{0};
    std::uint32_t special_slots{0};
};

struct AuditOptions {
    bool require_hard_flag{true};
    bool require_kill_flag{true};
    bool reject_adhoc{true};
    bool reject_get_task_allow{true};
};

struct AuditReport {
    std::vector<Issue> issues;
    std::vector<ArchitectureReport> architectures;

    [[nodiscard]] bool ok() const noexcept;
    [[nodiscard]] std::size_t error_count() const noexcept;
};

[[nodiscard]] AuditReport audit_bytes(
    const std::uint8_t* data,
    std::size_t size,
    const AuditOptions& options = {});

[[nodiscard]] inline AuditReport audit_bytes(
    const std::vector<std::uint8_t>& data,
    const AuditOptions& options = {}) {
    return audit_bytes(data.data(), data.size(), options);
}

}  // namespace macho_audit
