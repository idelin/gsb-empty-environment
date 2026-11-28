#ifndef CLASSGUARD_CLASS_FILE_VALIDATOR_H
#define CLASSGUARD_CLASS_FILE_VALIDATOR_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace classguard {

enum class ErrorCode : std::uint8_t {
    none = 0,
    input_too_large,
    io_error,
    truncated_file,
    invalid_magic,
    unsupported_version,
    invalid_constant_pool_count,
    invalid_constant_pool_tag,
    invalid_long_double_slot,
    invalid_modified_utf8,
    invalid_constant_pool_reference,
    constant_pool_cycle,
    invalid_class_access_flags,
    invalid_class_reference,
    invalid_super_class,
    duplicate_interface,
    invalid_member_access_flags,
    invalid_attribute,
    invalid_attribute_length,
    trailing_attribute_bytes,
    invalid_code_attribute,
    invalid_code_length,
    invalid_bytecode,
    truncated_instruction,
    invalid_bytecode_reference,
    invalid_branch_target,
    invalid_exception_table,
    invalid_local_index,
    excessive_max_stack,
    excessive_max_locals,
    invalid_constant_value,
    invalid_bootstrap_methods,
    invalid_stack_map_table,
    trailing_class_bytes,
};

struct Diagnostic {
    ErrorCode code = ErrorCode::none;
    std::size_t offset = 0;
    std::string message;
};

struct ValidationOptions {
    // JVMS u2 limits by default. Gateways may tighten these for policy control.
    std::uint16_t max_stack_limit = 65535U;
    std::uint16_t max_locals_limit = 65535U;
    std::size_t max_code_length_limit = 65535U;
    std::size_t max_file_size = 64U * 1024U * 1024U;
};

struct ValidationResult {
    bool valid = false;
    std::uint16_t major_version = 0;
    std::uint16_t minor_version = 0;
    std::size_t constant_pool_count = 0;
    std::size_t fields_validated = 0;
    std::size_t methods_validated = 0;
    std::size_t code_attributes_validated = 0;
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool ok() const noexcept { return valid; }
    [[nodiscard]] bool is_valid() const noexcept { return valid; }
};

// Validates an in-memory class file. The input buffer is never retained.
[[nodiscard]] ValidationResult validate_class(const std::uint8_t* data,
                                              std::size_t size,
                                              const ValidationOptions& options = {});

[[nodiscard]] ValidationResult validate_class(const std::vector<std::uint8_t>& data,
                                              const ValidationOptions& options = {});

// Convenience wrapper for gateway integrations that already own a path.
[[nodiscard]] ValidationResult validate_class_file(const std::string& path,
                                                   const ValidationOptions& options = {});

}  // namespace classguard

#endif  // CLASSGUARD_CLASS_FILE_VALIDATOR_H
