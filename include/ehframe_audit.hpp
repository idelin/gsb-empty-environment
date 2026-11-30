#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ehframe {

struct ByteView {
    const std::uint8_t* data;
    std::size_t size;

    constexpr ByteView() noexcept : data(nullptr), size(0) {}
    constexpr ByteView(const std::uint8_t* bytes, std::size_t length) noexcept
        : data(bytes), size(length) {}

    template <std::size_t N>
    constexpr explicit ByteView(const std::uint8_t (&bytes)[N]) noexcept
        : data(bytes), size(N) {}
};

enum class ErrorCode : std::uint8_t {
    none = 0,
    empty_section,
    truncated,
    invalid_length,
    invalid_extended_length,
    invalid_cie_id,
    unsupported_version,
    unsupported_address_size,
    invalid_augmentation,
    unsupported_augmentation,
    invalid_augmentation_length,
    invalid_pointer_encoding,
    invalid_cie_pointer,
    invalid_pc_range,
    arithmetic_overflow,
    invalid_leb128,
    invalid_register,
    invalid_cfa_instruction,
    state_stack_underflow,
    state_stack_overflow,
    state_stack_unbalanced,
    invalid_expression,
    expression_stack_underflow,
    expression_stack_overflow,
    expression_instruction_limit,
    expression_loop,
    expression_deref_unsafe,
    expression_branch_target,
    unsupported_expression,
    resource_limit,
    trailing_data,
};

const char* error_code_name(ErrorCode code) noexcept;

struct Diagnostic {
    ErrorCode code;
    std::uint64_t offset;
    std::string detail;
};

struct Limits {
    std::size_t max_records = 65536;
    std::size_t max_record_bytes = 64U * 1024U * 1024U;
    std::size_t max_augmentation_bytes = 16384;
    std::size_t max_cfa_instructions = 2000000;
    std::size_t max_state_depth = 64;
    std::size_t max_expression_bytes = 65536;
    std::size_t max_expression_instructions = 4096;
    std::size_t max_expression_stack = 256;
    std::size_t max_total_expression_instructions = 2000000;
    std::int64_t max_stack_address_offset = 16LL * 1024LL * 1024LL;
};

struct CieRecord {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::uint8_t version = 0;
    std::uint8_t address_size = 0;
    std::string augmentation;
    std::uint64_t code_alignment_factor = 0;
    std::int64_t data_alignment_factor = 0;
    std::uint8_t return_address_register = 0;
    bool has_z_augmentation = false;
    std::uint8_t fde_pointer_encoding = 0xff;
    std::uint8_t lsda_pointer_encoding = 0xff;
    std::uint8_t personality_pointer_encoding = 0xff;
    bool signal_frame = false;
    std::size_t instruction_count = 0;
    std::size_t expression_instruction_count = 0;
};

struct FdeRecord {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::uint64_t cie_pointer_field_offset = 0;
    std::uint64_t cie_pointer = 0;
    std::uint64_t cie_offset = 0;
    std::uint64_t pc_begin = 0;
    std::uint64_t pc_range = 0;
    std::uint64_t pc_end = 0;
    bool has_augmentation = false;
    bool has_lsda = false;
    std::size_t instruction_count = 0;
    std::size_t expression_instruction_count = 0;
};

struct AuditReport {
    std::vector<Diagnostic> diagnostics;
    std::vector<CieRecord> cies;
    std::vector<FdeRecord> fdes;
    std::uint64_t cfa_instruction_count = 0;
    std::uint64_t expression_instruction_count = 0;

    bool ok() const noexcept { return diagnostics.empty(); }
    const Diagnostic* first_error() const noexcept {
        return diagnostics.empty() ? nullptr : &diagnostics.front();
    }
};

class EhFrameAuditor {
public:
    explicit EhFrameAuditor(Limits limits = Limits()) noexcept;

    AuditReport audit(ByteView section) const;
    AuditReport audit(const void* data, std::size_t size) const;
    AuditReport audit(const std::vector<std::uint8_t>& section) const;

    const Limits& limits() const noexcept { return limits_; }

private:
    Limits limits_;
};

AuditReport audit_eh_frame(ByteView section, Limits limits = Limits());

}
