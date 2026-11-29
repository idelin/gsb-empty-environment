#ifndef ELF_GUARD_HPP
#define ELF_GUARD_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace elf_guard {

enum class ErrorCode {
    file_too_small,
    bad_elf_magic,
    bad_elf_class,
    bad_elf_data,
    bad_elf_header,
    bad_elf_type,
    bad_program_header_table,
    bad_section_header_table,
    bad_section_name_table,
    missing_program_header,
    missing_section,
    duplicate_section,
    range_overflow,
    file_range_out_of_bounds,
    bad_segment_alignment,
    bad_section_alignment,
    invalid_load_segment,
    invalid_dynamic_segment,
    invalid_eh_frame_segment,
    invalid_section_mapping,
    missing_executable_segment,
    bad_dynamic_table,
    invalid_dynsym,
    invalid_dynstr,
    bad_eh_frame_record,
    bad_cie,
    bad_fde,
    unsupported_cie_version,
    invalid_augmentation,
    unsupported_pointer_encoding,
    invalid_pointer_encoding,
    bad_cfi_instruction,
    cie_target_invalid,
    fde_pc_invalid,
    fde_pc_not_executable,
    fde_pc_overlap,
    bad_gnu_hash_header,
    bad_gnu_hash_bloom,
    bad_gnu_hash_layout,
    bad_gnu_hash_symoffset,
    bad_gnu_hash_bucket,
    bad_gnu_hash_chain,
    gnu_hash_chain_overlap,
    gnu_hash_hash_mismatch,
    gnu_hash_bloom_mismatch
};

struct AuditError {
    ErrorCode code;
    std::uint64_t offset;
    std::string message;
};

struct AuditStatistics {
    std::uint64_t program_headers = 0;
    std::uint64_t section_headers = 0;
    std::uint64_t executable_load_segments = 0;
    std::uint64_t cie_count = 0;
    std::uint64_t fde_count = 0;
    std::uint64_t gnu_hash_buckets = 0;
    std::uint64_t gnu_hash_symbols = 0;
};

struct AuditReport {
    std::vector<AuditError> errors;
    AuditStatistics stats;

    [[nodiscard]] bool ok() const noexcept { return errors.empty(); }
};

// Audits an untrusted ELF64 image without modifying or dereferencing any
// virtual addresses encoded in the image. The input must remain alive only for
// the duration of the call.
[[nodiscard]] AuditReport audit_elf64(const std::uint8_t* data, std::size_t size);

[[nodiscard]] inline AuditReport audit_elf64(const std::vector<std::uint8_t>& image)
{
    return audit_elf64(image.data(), image.size());
}

} // namespace elf_guard

#endif
