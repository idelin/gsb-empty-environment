#include "classguard/class_file_validator.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
int tests_run = 0;

void check(bool condition, const std::string& message) {
    ++tests_run;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

class Writer {
public:
    [[nodiscard]] std::size_t position() const { return bytes_.size(); }

    void u1(std::uint8_t value) { bytes_.push_back(value); }

    void u2(std::uint16_t value) {
        bytes_.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
        bytes_.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    }

    void u4(std::uint32_t value) {
        bytes_.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
        bytes_.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
        bytes_.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
        bytes_.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    }

    void raw(const std::vector<std::uint8_t>& values) {
        bytes_.insert(bytes_.end(), values.begin(), values.end());
    }

    void utf8(const std::string& text) {
        u1(1U);
        u2(static_cast<std::uint16_t>(text.size()));
        for (const char character : text) {
            bytes_.push_back(static_cast<std::uint8_t>(character));
        }
    }

    void patch_u4(std::size_t position, std::uint32_t value) {
        bytes_[position] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
        bytes_[position + 1U] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
        bytes_[position + 2U] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
        bytes_[position + 3U] = static_cast<std::uint8_t>(value & 0xFFU);
    }

    [[nodiscard]] std::uint32_t read_u4(std::size_t position) const {
        return (static_cast<std::uint32_t>(bytes_[position]) << 24U) |
               (static_cast<std::uint32_t>(bytes_[position + 1U]) << 16U) |
               (static_cast<std::uint32_t>(bytes_[position + 2U]) << 8U) |
               static_cast<std::uint32_t>(bytes_[position + 3U]);
    }

    [[nodiscard]] const std::vector<std::uint8_t>& bytes() const { return bytes_; }

private:
    std::vector<std::uint8_t> bytes_;
};

struct ExceptionSpec {
    std::uint16_t start_pc = 0;
    std::uint16_t end_pc = 0;
    std::uint16_t handler_pc = 0;
    std::uint16_t catch_type = 0;
};

struct ClassFixture {
    std::vector<std::uint8_t> bytes;
    std::size_t code_attribute_length_position = 0;
    std::size_t code_length_position = 0;
    std::size_t code_array_position = 0;
};

ClassFixture make_class(const std::vector<std::uint8_t>& code,
                        std::uint16_t max_stack = 1,
                        std::uint16_t max_locals = 1,
                        const std::vector<ExceptionSpec>& exceptions = {}) {
    Writer writer;
    writer.u4(0xCAFEBABEU);
    writer.u2(0U);
    writer.u2(52U);
    writer.u2(8U);

    writer.utf8("java/lang/Object");
    writer.u1(7U);
    writer.u2(1U);
    writer.utf8("ClassGuardFixture");
    writer.u1(7U);
    writer.u2(3U);
    writer.utf8("<init>");
    writer.utf8("()V");
    writer.utf8("Code");

    writer.u2(0x0021U);
    writer.u2(4U);
    writer.u2(2U);
    writer.u2(0U);
    writer.u2(0U);
    writer.u2(1U);

    writer.u2(0x0001U);
    writer.u2(5U);
    writer.u2(6U);
    writer.u2(1U);
    writer.u2(7U);

    ClassFixture fixture;
    fixture.code_attribute_length_position = writer.position();
    writer.u4(0U);
    const std::size_t code_info_start = writer.position();
    writer.u2(max_stack);
    writer.u2(max_locals);
    fixture.code_length_position = writer.position();
    writer.u4(static_cast<std::uint32_t>(code.size()));
    fixture.code_array_position = writer.position();
    writer.raw(code);
    writer.u2(static_cast<std::uint16_t>(exceptions.size()));
    for (const ExceptionSpec& entry : exceptions) {
        writer.u2(entry.start_pc);
        writer.u2(entry.end_pc);
        writer.u2(entry.handler_pc);
        writer.u2(entry.catch_type);
    }
    writer.u2(0U);
    writer.patch_u4(fixture.code_attribute_length_position,
                    static_cast<std::uint32_t>(writer.position() - code_info_start));
    writer.u2(0U);
    fixture.bytes = writer.bytes();
    return fixture;
}

bool has_error(const classguard::ValidationResult& result, classguard::ErrorCode code) {
    for (const classguard::Diagnostic& diagnostic : result.diagnostics) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

void test_valid_class_and_control_flow() {
    const ClassFixture fixture = make_class({0xB1U});
    const classguard::ValidationResult result = classguard::validate_class(fixture.bytes);
    check(result.ok(), "minimal valid class should parse");
    check(result.diagnostics.empty(), "valid class must have no diagnostics");
    check(result.constant_pool_count == 8U, "constant pool count should be reported");
    check(result.methods_validated == 1U, "one method should be validated");
    check(result.code_attributes_validated == 1U, "one Code attribute should be validated");

    const std::vector<std::uint8_t> control_flow = {
        0x03U, 0x99U, 0x00U, 0x03U, 0x04U, 0xA7U, 0x00U, 0x03U, 0xB1U,
    };
    const ExceptionSpec handler{0U, 8U, 4U, 0U};
    const ClassFixture branch_fixture =
        make_class(control_flow, 2U, 1U, std::vector<ExceptionSpec>{handler});
    const classguard::ValidationResult branch_result =
        classguard::validate_class(branch_fixture.bytes);
    check(branch_result.ok(), "valid branches and exception table should pass");
}

void test_module_info_and_version_limits() {
    Writer module;
    module.u4(0xCAFEBABEU);
    module.u2(0U);
    module.u2(66U);
    module.u2(3U);
    module.utf8("module-info");
    module.u1(7U);
    module.u2(1U);
    module.u2(0x8000U);
    module.u2(2U);
    module.u2(0U);
    module.u2(0U);
    module.u2(0U);
    module.u2(0U);
    module.u2(0U);
    const classguard::ValidationResult module_result =
        classguard::validate_class(module.bytes());
    check(module_result.ok(), "legal module-info with major 66 should pass");
    check(module_result.major_version == 66U, "major version should be reported");

    Writer unsupported;
    unsupported.u4(0xCAFEBABEU);
    unsupported.u2(0U);
    unsupported.u2(67U);
    unsupported.u2(1U);
    const classguard::ValidationResult unsupported_result =
        classguard::validate_class(unsupported.bytes());
    check(!unsupported_result.ok(), "major version 67 must be rejected");
    check(has_error(unsupported_result, classguard::ErrorCode::unsupported_version),
          "version policy violation should be explicit");

    Writer bad_magic;
    bad_magic.u4(0xDEADBEEFU);
    const classguard::ValidationResult bad_magic_result =
        classguard::validate_class(bad_magic.bytes());
    check(!bad_magic_result.ok(), "wrong magic must be rejected");
    check(has_error(bad_magic_result, classguard::ErrorCode::invalid_magic),
          "magic mismatch should be explicit");
}

void test_valid_tableswitch() {
    const std::vector<std::uint8_t> code = {
        0xAAU,
        0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x18U,
        0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x01U,
        0x00U, 0x00U, 0x00U, 0x18U,
        0x00U, 0x00U, 0x00U, 0x18U,
        0xB1U,
    };
    const ClassFixture fixture = make_class(code, 1U, 1U);
    const classguard::ValidationResult result = classguard::validate_class(fixture.bytes);
    check(result.ok(), "properly aligned tableswitch with valid targets should pass");
}

void test_long_double_slot_overflow() {
    Writer writer;
    writer.u4(0xCAFEBABEU);
    writer.u2(0U);
    writer.u2(52U);
    writer.u2(2U);
    writer.u1(5U);
    writer.u4(0U);
    writer.u4(0U);
    const classguard::ValidationResult result = classguard::validate_class(writer.bytes());
    check(!result.ok(), "Long constant without a reserved second slot must fail");
    check(has_error(result, classguard::ErrorCode::invalid_long_double_slot),
          "Long slot overflow should use invalid_long_double_slot");
}

void test_modified_utf8_rejection() {
    Writer writer;
    writer.u4(0xCAFEBABEU);
    writer.u2(0U);
    writer.u2(52U);
    writer.u2(2U);
    writer.u1(1U);
    writer.u2(1U);
    writer.u1(0x00U);
    const classguard::ValidationResult raw_zero =
        classguard::validate_class(writer.bytes());
    check(!raw_zero.ok(), "raw NUL in Modified UTF-8 must fail");
    check(has_error(raw_zero, classguard::ErrorCode::invalid_modified_utf8),
          "raw NUL should be rejected as invalid Modified UTF-8");

    Writer truncated;
    truncated.u4(0xCAFEBABEU);
    truncated.u2(0U);
    truncated.u2(52U);
    truncated.u2(2U);
    truncated.u1(1U);
    truncated.u2(1U);
    truncated.u1(0xC2U);
    const classguard::ValidationResult truncated_result =
        classguard::validate_class(truncated.bytes());
    check(!truncated_result.ok(), "truncated two-byte Modified UTF-8 must fail");
    check(has_error(truncated_result, classguard::ErrorCode::invalid_modified_utf8),
          "truncated Modified UTF-8 sequence should be rejected");
}

void test_constant_pool_type_mismatch() {
    Writer writer;
    writer.u4(0xCAFEBABEU);
    writer.u2(0U);
    writer.u2(52U);
    writer.u2(3U);
    writer.u1(7U);
    writer.u2(2U);
    writer.u1(3U);
    writer.u4(0U);
    const classguard::ValidationResult result = classguard::validate_class(writer.bytes());
    check(!result.ok(), "Class.name_index pointing to Integer must fail");
    check(has_error(result, classguard::ErrorCode::invalid_constant_pool_reference),
          "type mismatch should be reported as an invalid constant reference");
}

void test_constant_pool_cycle() {
    Writer writer;
    writer.u4(0xCAFEBABEU);
    writer.u2(0U);
    writer.u2(52U);
    writer.u2(3U);
    writer.u1(9U);
    writer.u2(1U);
    writer.u2(2U);
    writer.u1(12U);
    writer.u2(2U);
    writer.u2(2U);
    const classguard::ValidationResult result = classguard::validate_class(writer.bytes());
    check(!result.ok(), "constant pool self-reference must fail");
    check(has_error(result, classguard::ErrorCode::constant_pool_cycle),
          "constant pool loop should be reported explicitly");
}

void test_goto_into_instruction_operand() {
    const std::vector<std::uint8_t> code = {
        0xA7U, 0x00U, 0x02U, 0x10U, 0x01U, 0xB1U,
    };
    const ClassFixture fixture = make_class(code, 1U, 1U);
    const classguard::ValidationResult result = classguard::validate_class(fixture.bytes);
    check(!result.ok(), "goto into the middle of an instruction must fail");
    check(has_error(result, classguard::ErrorCode::invalid_branch_target),
          "goto target must be an instruction start");
}

void test_valid_lookupswitch_and_wide() {
    const std::vector<std::uint8_t> lookup = {
        0xABU,
        0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x14U,
        0x00U, 0x00U, 0x00U, 0x01U,
        0x00U, 0x00U, 0x00U, 0x05U,
        0x00U, 0x00U, 0x00U, 0x14U,
        0xB1U,
    };
    const ClassFixture lookup_fixture = make_class(lookup, 1U, 1U);
    const classguard::ValidationResult lookup_result =
        classguard::validate_class(lookup_fixture.bytes);
    check(lookup_result.ok(), "sorted lookupswitch with valid targets should pass");

    const std::vector<std::uint8_t> wide_code = {
        0xC4U, 0x15U, 0x00U, 0x05U, 0xB1U,
    };
    const ClassFixture wide_fixture = make_class(wide_code, 1U, 6U);
    const classguard::ValidationResult wide_result =
        classguard::validate_class(wide_fixture.bytes);
    check(wide_result.ok(), "wide iload with sufficient max_locals should pass");

    const ClassFixture wide_overflow = make_class(wide_code, 1U, 5U);
    const classguard::ValidationResult wide_overflow_result =
        classguard::validate_class(wide_overflow.bytes);
    check(!wide_overflow_result.ok(), "wide local index at max_locals must fail");
    check(has_error(wide_overflow_result, classguard::ErrorCode::invalid_local_index),
          "wide local overflow should be reported");
}

std::vector<std::uint8_t> tableswitch_code(std::uint32_t high) {
    return {
        0xAAU,
        0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U,
        static_cast<std::uint8_t>((high >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((high >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((high >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(high & 0xFFU),
    };
}

void test_tableswitch_padding_and_range_overflow() {
    std::vector<std::uint8_t> bad_padding = tableswitch_code(0U);
    bad_padding[1U] = 0x7FU;
    const ClassFixture padding_fixture = make_class(bad_padding, 1U, 1U);
    const classguard::ValidationResult padding_result =
        classguard::validate_class(padding_fixture.bytes);
    check(!padding_result.ok(), "non-zero tableswitch padding must fail");
    check(has_error(padding_result, classguard::ErrorCode::invalid_bytecode),
          "switch padding attack should be reported as invalid bytecode");

    const ClassFixture inverted_fixture =
        make_class(tableswitch_code(0xFFFFFFFFU), 1U, 1U);
    const classguard::ValidationResult inverted_result =
        classguard::validate_class(inverted_fixture.bytes);
    check(!inverted_result.ok(), "tableswitch high < low must fail");
    check(has_error(inverted_result, classguard::ErrorCode::invalid_bytecode),
          "inverted tableswitch range should be rejected");

    std::vector<std::uint8_t> large_range = tableswitch_code(0x7FFFFFFFU);
    large_range[8U] = 0xFFU;
    large_range[9U] = 0xFFU;
    large_range[10U] = 0xFFU;
    large_range[11U] = 0xFFU;
    const ClassFixture large_range_fixture = make_class(large_range, 1U, 1U);
    const classguard::ValidationResult large_range_result =
        classguard::validate_class(large_range_fixture.bytes);
    check(!large_range_result.ok(), "tableswitch entry-count overflow must fail");
    check(has_error(large_range_result, classguard::ErrorCode::truncated_instruction),
          "oversized tableswitch jump table should be detected before reading it");

    std::vector<std::uint8_t> middle_target = tableswitch_code(0U);
    middle_target.push_back(0x00U);
    middle_target.push_back(0x00U);
    middle_target.push_back(0x00U);
    middle_target.push_back(0x11U);
    const std::vector<std::uint8_t> trailing_code = {
        0x00U, 0x00U, 0x00U, 0x00U,
        0x10U, 0x01U, 0xB1U,
    };
    middle_target.insert(middle_target.end(), trailing_code.begin(), trailing_code.end());
    const ClassFixture middle_fixture = make_class(middle_target, 1U, 1U);
    const classguard::ValidationResult middle_result =
        classguard::validate_class(middle_fixture.bytes);
    check(!middle_result.ok(), "tableswitch target inside table bytes must fail");
    check(has_error(middle_result, classguard::ErrorCode::invalid_branch_target),
          "switch table target must be an instruction start");
}

void test_exception_and_local_bounds() {
    const ExceptionSpec invalid_range{0U, 0U, 0U, 0U};
    const ClassFixture exception_fixture =
        make_class({0xB1U}, 1U, 1U, std::vector<ExceptionSpec>{invalid_range});
    const classguard::ValidationResult exception_result =
        classguard::validate_class(exception_fixture.bytes);
    check(!exception_result.ok(), "exception start_pc >= end_pc must fail");
    check(has_error(exception_result, classguard::ErrorCode::invalid_exception_table),
          "invalid exception range should use invalid_exception_table");

    const ClassFixture local_fixture = make_class({0x1EU}, 1U, 1U);
    const classguard::ValidationResult local_result =
        classguard::validate_class(local_fixture.bytes);
    check(!local_result.ok(), "lload_0 requires two local slots");
    check(has_error(local_result, classguard::ErrorCode::invalid_local_index),
          "long local access beyond max_locals should fail");
}

void test_truncated_instruction_and_attribute_tail() {
    const ClassFixture truncated_fixture = make_class({0x11U}, 1U, 1U);
    const classguard::ValidationResult truncated_result =
        classguard::validate_class(truncated_fixture.bytes);
    check(!truncated_result.ok(), "sipush without operands must fail");
    check(has_error(truncated_result, classguard::ErrorCode::truncated_instruction),
          "truncated instruction should be detected");

    ClassFixture smuggled = make_class({0xB1U}, 1U, 1U);
    const std::uint32_t declared =
        (static_cast<std::uint32_t>(smuggled.bytes[smuggled.code_attribute_length_position]) << 24U) |
        (static_cast<std::uint32_t>(smuggled.bytes[smuggled.code_attribute_length_position + 1U])
         << 16U) |
        (static_cast<std::uint32_t>(smuggled.bytes[smuggled.code_attribute_length_position + 2U])
         << 8U) |
        static_cast<std::uint32_t>(smuggled.bytes[smuggled.code_attribute_length_position + 3U]);
    smuggled.bytes[smuggled.code_attribute_length_position] =
        static_cast<std::uint8_t>(((declared + 1U) >> 24U) & 0xFFU);
    smuggled.bytes[smuggled.code_attribute_length_position + 1U] =
        static_cast<std::uint8_t>(((declared + 1U) >> 16U) & 0xFFU);
    smuggled.bytes[smuggled.code_attribute_length_position + 2U] =
        static_cast<std::uint8_t>(((declared + 1U) >> 8U) & 0xFFU);
    smuggled.bytes[smuggled.code_attribute_length_position + 3U] =
        static_cast<std::uint8_t>((declared + 1U) & 0xFFU);
    const classguard::ValidationResult smuggled_result =
        classguard::validate_class(smuggled.bytes);
    check(!smuggled_result.ok(), "Code attribute with an extra declared byte must fail");
    check(has_error(smuggled_result, classguard::ErrorCode::trailing_attribute_bytes),
          "unconsumed Code attribute bytes should be rejected");
}

void test_configurable_resource_limits() {
    const ClassFixture fixture = make_class({0xB1U}, 3U, 1U);
    classguard::ValidationOptions options;
    options.max_stack_limit = 2U;
    const classguard::ValidationResult stack_result =
        classguard::validate_class(fixture.bytes, options);
    check(!stack_result.ok(), "max_stack above policy limit must fail");
    check(has_error(stack_result, classguard::ErrorCode::excessive_max_stack),
          "stack policy violation should be explicit");

    const ClassFixture local_fixture = make_class({0xB1U}, 1U, 20U);
    options = classguard::ValidationOptions{};
    options.max_locals_limit = 8U;
    const classguard::ValidationResult local_result =
        classguard::validate_class(local_fixture.bytes, options);
    check(!local_result.ok(), "max_locals above policy limit must fail");
    check(has_error(local_result, classguard::ErrorCode::excessive_max_locals),
          "locals policy violation should be explicit");
}

}  // namespace

int main() {
    test_valid_class_and_control_flow();
    test_module_info_and_version_limits();
    test_valid_tableswitch();
    test_long_double_slot_overflow();
    test_modified_utf8_rejection();
    test_constant_pool_type_mismatch();
    test_constant_pool_cycle();
    test_goto_into_instruction_operand();
    test_valid_lookupswitch_and_wide();
    test_tableswitch_padding_and_range_overflow();
    test_exception_and_local_bounds();
    test_truncated_instruction_and_attribute_tail();
    test_configurable_resource_limits();

    std::cout << tests_run << " checks, " << failures << " failures\n";
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
