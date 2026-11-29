#pragma once

#include "pe_audit/sha256.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pe_audit {

enum class Severity {
    warning,
    error,
};

enum class Code {
    null_input,
    file_too_small,
    invalid_dos_magic,
    invalid_pe_offset,
    invalid_pe_signature,
    invalid_coff_header,
    invalid_optional_header,
    unsupported_optional_magic,
    too_many_data_directories,
    invalid_data_directory_table,
    invalid_size_of_headers,
    invalid_section_table,
    section_raw_range_overflow,
    section_raw_out_of_bounds,
    section_virtual_range_overflow,
    section_raw_overlaps_headers,
    section_virtual_overlaps_headers,
    section_raw_ranges_overlap,
    section_virtual_ranges_overlap,
    certificate_table_missing,
    certificate_directory_invalid,
    certificate_offset_unaligned,
    certificate_offset_before_sections,
    certificate_range_out_of_bounds,
    invalid_win_certificate,
    certificate_revision_unsupported,
    certificate_type_unsupported,
    certificate_length_invalid,
    certificate_padding_nonzero,
    certificate_chain_too_long,
    certificate_chain_bounds,
    certificate_overlay,
    relocation_directory_invalid,
    relocation_directory_out_of_bounds,
    relocation_directory_unaligned,
    relocation_block_size_invalid,
    relocation_block_alignment_invalid,
    relocation_block_out_of_bounds,
    relocation_type_unsupported,
    relocation_target_overflow,
    relocation_target_out_of_bounds,
    relocation_target_in_headers,
    delay_load_directory_invalid,
    delay_load_directory_out_of_bounds,
    delay_load_directory_unaligned,
    delay_load_non_rva_mode,
    delay_load_attributes_invalid,
    delay_load_terminator_missing,
    delay_load_descriptor_after_terminator,
    delay_load_field_missing,
    delay_load_field_out_of_bounds,
    delay_load_name_invalid,
    delay_load_path_traversal,
    delay_load_iat_executable,
    delay_load_iat_not_writable,
    authenticode_hash_range_invalid,
};

struct Diagnostic {
    Code code{};
    Severity severity{Severity::error};
    std::uint64_t file_offset{0};
    std::string message;
};

struct Digest {
    std::array<std::uint8_t, 32> bytes{};
    std::string hex;
};

struct SectionInfo {
    std::string name;
    std::uint32_t virtual_address{0};
    std::uint32_t virtual_size{0};
    std::uint32_t raw_offset{0};
    std::uint32_t raw_size{0};
    std::uint32_t characteristics{0};
};

struct CertificateInfo {
    std::uint64_t file_offset{0};
    std::uint32_t length{0};
    std::uint16_t revision{0};
    std::uint16_t type{0};
};

struct RelocationSummary {
    std::size_t block_count{0};
    std::size_t entry_count{0};
    std::size_t applied_entry_count{0};
};

struct DelayLoadInfo {
    std::uint32_t attributes{0};
    std::uint32_t dll_name_rva{0};
    std::uint32_t module_handle_rva{0};
    std::uint32_t iat_rva{0};
    std::uint32_t int_rva{0};
    std::string dll_name;
};

struct AuditOptions {
    bool require_authenticode_certificate{true};
};

struct AuditResult {
    std::vector<Diagnostic> diagnostics;
    std::vector<SectionInfo> sections;
    std::vector<CertificateInfo> certificates;
    std::vector<DelayLoadInfo> delay_loads;
    RelocationSummary relocations;
    std::optional<Digest> authenticode_sha256;

    bool ok() const noexcept;
    bool has(Code code) const noexcept;
    bool has_error() const noexcept;
    const Diagnostic* first(Code code) const noexcept;
};

AuditResult Audit(const std::uint8_t* data, std::size_t size,
                  const AuditOptions& options = {});

inline AuditResult Audit(const std::vector<std::uint8_t>& data,
                         const AuditOptions& options = {}) {
    return Audit(data.data(), data.size(), options);
}

bool VerifyAuthenticodeSha256(
    const AuditResult& result,
    const std::array<std::uint8_t, 32>& expected) noexcept;

inline bool VerifyAuthenticodeSha256(const AuditResult& result,
                                     const Digest& expected) noexcept {
    return VerifyAuthenticodeSha256(result, expected.bytes);
}

}  // namespace pe_audit
