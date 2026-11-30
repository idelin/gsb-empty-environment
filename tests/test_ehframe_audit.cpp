#include "ehframe_audit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void put_u8(Bytes& output, std::uint8_t value) {
    output.push_back(value);
}

void put_u32(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>(value & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffU));
}

void put_u64(Bytes& output, std::uint64_t value) {
    for (unsigned shift = 0U; shift < 64U; shift += 8U) {
        output.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffU));
    }
}

void patch_u32(Bytes& output, std::size_t offset, std::uint32_t value) {
    output[offset] = static_cast<std::uint8_t>(value & 0xffU);
    output[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    output[offset + 2U] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    output[offset + 3U] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
}

void put_uleb(Bytes& output, std::uint64_t value) {
    do {
        std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7fU);
        value >>= 7U;
        if (value != 0U) {
            byte = static_cast<std::uint8_t>(byte | 0x80U);
        }
        output.push_back(byte);
    } while (value != 0U);
}

void put_sleb(Bytes& output, std::int64_t value) {
    bool more = true;
    while (more) {
        const std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7f);
        const bool sign = (byte & 0x40U) != 0U;
        value >>= 7;
        more = !((value == 0 && !sign) || (value == -1 && sign));
        if (more) {
            output.push_back(static_cast<std::uint8_t>(byte | 0x80U));
        } else {
            output.push_back(byte);
        }
    }
}

void append(Bytes& output, std::initializer_list<std::uint8_t> values) {
    output.insert(output.end(), values.begin(), values.end());
}

std::uint64_t append_record(Bytes& output, const Bytes& body) {
    const std::uint64_t offset = static_cast<std::uint64_t>(output.size());
    if (body.size() > static_cast<std::size_t>(
                          std::numeric_limits<std::uint32_t>::max())) {
        std::abort();
    }
    put_u32(output, static_cast<std::uint32_t>(body.size()));
    output.insert(output.end(), body.begin(), body.end());
    return offset;
}

std::uint64_t append_extended_record(Bytes& output, const Bytes& body) {
    const std::uint64_t offset = static_cast<std::uint64_t>(output.size());
    put_u32(output, 0xffffffffU);
    put_u64(output, static_cast<std::uint64_t>(body.size()));
    output.insert(output.end(), body.begin(), body.end());
    return offset;
}

struct CieOptions {
    std::uint8_t version = 1;
    std::string augmentation = "zR";
    std::uint64_t code_alignment = 1;
    std::int64_t data_alignment = -8;
    std::uint64_t return_register = 16;
    std::uint8_t fde_encoding = 0x1b;
    std::uint8_t lsda_encoding = 0x1b;
    std::uint8_t personality_encoding = 0x9b;
    Bytes instructions;
};

std::uint64_t append_cie(Bytes& output, const CieOptions& options = CieOptions()) {
    Bytes body;
    put_u32(body, 0U);
    put_u8(body, options.version);
    body.insert(body.end(), options.augmentation.begin(),
                options.augmentation.end());
    put_u8(body, 0U);
    put_uleb(body, options.code_alignment);
    put_sleb(body, options.data_alignment);
    if (options.version == 1U) {
        put_u8(body, static_cast<std::uint8_t>(options.return_register));
    } else {
        put_uleb(body, options.return_register);
    }

    const bool has_z =
        !options.augmentation.empty() && options.augmentation.front() == 'z';
    if (has_z) {
        Bytes augmentation_data;
        for (std::size_t index = 1U; index < options.augmentation.size(); ++index) {
            const char kind = options.augmentation[index];
            if (kind == 'L') {
                put_u8(augmentation_data, options.lsda_encoding);
            } else if (kind == 'P') {
                put_u8(augmentation_data, options.personality_encoding);
                put_u32(augmentation_data, 0U);
            } else if (kind == 'R') {
                put_u8(augmentation_data, options.fde_encoding);
            } else if (kind != 'S') {
                std::abort();
            }
        }
        put_uleb(body, static_cast<std::uint64_t>(augmentation_data.size()));
        body.insert(body.end(), augmentation_data.begin(), augmentation_data.end());
    }
    body.insert(body.end(), options.instructions.begin(), options.instructions.end());
    return append_record(output, body);
}

void put_encoded_pointer(Bytes& output, std::size_t field_offset,
                         std::uint64_t value, std::uint8_t encoding) {
    const std::uint8_t format = static_cast<std::uint8_t>(encoding & 0x0fU);
    const std::uint8_t application =
        static_cast<std::uint8_t>(encoding & 0x70U);
    std::uint64_t encoded = value;
    if (application == 0x10U) {
        if (value < static_cast<std::uint64_t>(field_offset)) {
            std::abort();
        }
        encoded = value - static_cast<std::uint64_t>(field_offset);
    }
    switch (format) {
        case 0x00:
            put_u64(output, encoded);
            break;
        case 0x01:
            put_uleb(output, encoded);
            break;
        case 0x03:
            put_u32(output, static_cast<std::uint32_t>(encoded));
            break;
        case 0x04:
            put_u64(output, encoded);
            break;
        case 0x0b:
            put_u32(output, static_cast<std::uint32_t>(encoded));
            break;
        case 0x0c:
            put_u64(output, encoded);
            break;
        default:
            std::abort();
    }
}

std::uint64_t append_fde(Bytes& output, std::uint64_t cie_offset,
                         const CieOptions& options, std::uint64_t pc_begin,
                         std::uint64_t pc_range, const Bytes& instructions,
                         const Bytes& augmentation_data = Bytes()) {
    const std::uint64_t record_offset = static_cast<std::uint64_t>(output.size());
    Bytes body;
    const std::uint64_t pointer_field =
        record_offset + 4U + static_cast<std::uint64_t>(body.size());
    put_u32(body, static_cast<std::uint32_t>(pointer_field - cie_offset));
    const std::uint64_t location_field =
        record_offset + 4U + static_cast<std::uint64_t>(body.size());
    put_encoded_pointer(body, static_cast<std::size_t>(location_field), pc_begin,
                        options.fde_encoding);
    const std::uint64_t range_field =
        record_offset + 4U + static_cast<std::uint64_t>(body.size());
    put_encoded_pointer(body, static_cast<std::size_t>(range_field), pc_range,
                        static_cast<std::uint8_t>(options.fde_encoding & 0x0fU));
    const bool has_z =
        !options.augmentation.empty() && options.augmentation.front() == 'z';
    if (has_z) {
        put_uleb(body, static_cast<std::uint64_t>(augmentation_data.size()));
        body.insert(body.end(), augmentation_data.begin(), augmentation_data.end());
    }
    body.insert(body.end(), instructions.begin(), instructions.end());
    if (body.size() > static_cast<std::size_t>(
                          std::numeric_limits<std::uint32_t>::max())) {
        std::abort();
    }
    put_u32(output, static_cast<std::uint32_t>(body.size()));
    output.insert(output.end(), body.begin(), body.end());
    return record_offset;
}

Bytes cfa_expression(std::initializer_list<std::uint8_t> expression) {
    Bytes instruction;
    put_u8(instruction, 0x0f);
    put_uleb(instruction, static_cast<std::uint64_t>(expression.size()));
    instruction.insert(instruction.end(), expression.begin(), expression.end());
    return instruction;
}

Bytes register_expression(std::uint8_t opcode, std::uint64_t reg,
                          std::initializer_list<std::uint8_t> expression) {
    Bytes instruction;
    put_u8(instruction, opcode);
    put_uleb(instruction, reg);
    put_uleb(instruction, static_cast<std::uint64_t>(expression.size()));
    instruction.insert(instruction.end(), expression.begin(), expression.end());
    return instruction;
}

Bytes val_expression(std::uint64_t reg,
                     std::initializer_list<std::uint8_t> expression) {
    return register_expression(0x16, reg, expression);
}

std::vector<std::uint8_t> actual_clang_x86_64_eh_frame() {
    return {
        0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x7a, 0x52, 0x00, 0x01, 0x78, 0x10, 0x01,
        0x1b, 0x0c, 0x07, 0x08, 0x90, 0x01, 0x00, 0x00,
        0x1c, 0x00, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00,
        0x00, 0x41, 0x0e, 0x10, 0x86, 0x02, 0x43, 0x0d,
        0x06, 0x45, 0x0c, 0x07, 0x08, 0x00, 0x00, 0x00,
        0x1c, 0x00, 0x00, 0x00, 0x3c, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00,
        0x00, 0x41, 0x0e, 0x10, 0x86, 0x02, 0x43, 0x0d,
        0x06, 0x52, 0x0c, 0x07, 0x08, 0x00, 0x00, 0x00,
    };
}

void expect_error(const Bytes& section, ehframe::ErrorCode expected,
                  const char* label) {
    const ehframe::AuditReport report = ehframe::audit_eh_frame(
        ehframe::ByteView(section.data(), section.size()));
    if (report.ok()) {
        std::fprintf(stderr, "FAIL %s: expected %s, audit succeeded\n", label,
                     ehframe::error_code_name(expected));
        ++failures;
        return;
    }
    const ehframe::Diagnostic* error = report.first_error();
    if (error == nullptr || error->code != expected) {
        std::fprintf(stderr, "FAIL %s: expected %s, got %s (%s)\n", label,
                     ehframe::error_code_name(expected),
                     error == nullptr ? "none"
                                      : ehframe::error_code_name(error->code),
                     error == nullptr ? "" : error->detail.c_str());
        ++failures;
    }
}

void test_actual_clang_eh_frame() {
    const Bytes section = actual_clang_x86_64_eh_frame();
    const ehframe::AuditReport report = ehframe::audit_eh_frame(
        ehframe::ByteView(section.data(), section.size()));
    CHECK(report.ok());
    if (!report.ok()) {
        const ehframe::Diagnostic* error = report.first_error();
        std::fprintf(stderr, "actual clang fixture error: %s (%s) at %llu\n",
                     error == nullptr ? "none"
                                      : ehframe::error_code_name(error->code),
                     error == nullptr ? "" : error->detail.c_str(),
                     static_cast<unsigned long long>(
                         error == nullptr ? 0U : error->offset));
        return;
    }
    CHECK(report.cies.size() == 1U);
    CHECK(report.fdes.size() == 2U);
    CHECK(report.cies.front().version == 1U);
    CHECK(report.cies.front().augmentation == "zR");
    CHECK(report.cies.front().return_address_register == 16U);
    CHECK(report.fdes[0].pc_range == 0x0aU);
    CHECK(report.fdes[1].pc_range == 0x17U);
    CHECK(report.fdes[1].pc_end - report.fdes[1].pc_begin == 0x17U);
}

void test_gcc_style_zplr() {
    Bytes section;
    CieOptions cie;
    cie.augmentation = "zPLR";
    append_cie(section, cie);
    append_fde(section, 0U, cie, 0x1000U, 0x40U,
               Bytes{0x0c, 0x07, 0x08, 0x90, 0x01, 0x00},
               Bytes{0x00, 0x00, 0x00, 0x00});
    const ehframe::AuditReport report = ehframe::audit_eh_frame(
        ehframe::ByteView(section.data(), section.size()));
    CHECK(report.ok());
    CHECK(report.cies.size() == 1U);
    CHECK(report.cies.front().augmentation == "zPLR");
    CHECK(report.cies.front().lsda_pointer_encoding == 0x1bU);
    CHECK(report.fdes.size() == 1U);
    CHECK(report.fdes.front().has_lsda);
    CHECK(report.fdes.front().pc_begin == 0x1000U);
}

void test_version_three_cie() {
    Bytes section;
    CieOptions cie;
    cie.version = 3U;
    cie.augmentation = "zR";
    cie.return_register = 16U;
    append_cie(section, cie);
    append_fde(section, 0U, cie, 0x200U, 0x20U,
               Bytes{0x0c, 0x07, 0x08, 0x00});
    const ehframe::AuditReport report = ehframe::audit_eh_frame(
        ehframe::ByteView(section.data(), section.size()));
    CHECK(report.ok());
    CHECK(report.cies.front().version == 3U);
}

void test_extended_length() {
    Bytes body;
    put_u32(body, 0U);
    put_u8(body, 1U);
    put_u8(body, 0U);
    put_uleb(body, 1U);
    put_sleb(body, -8);
    put_u8(body, 16U);
    append(body, {0x0c, 0x07, 0x08});
    Bytes section;
    append_extended_record(section, body);
    const ehframe::AuditReport report = ehframe::audit_eh_frame(
        ehframe::ByteView(section.data(), section.size()));
    CHECK(report.ok());
    CHECK(report.cies.size() == 1U);
    CHECK(report.cies.front().length == static_cast<std::uint64_t>(body.size()));
}

void test_forged_cie_pointer() {
    Bytes section;
    CieOptions cie;
    append_cie(section, cie);
    const std::uint64_t fde_offset =
        append_fde(section, 0U, cie, 0x1000U, 0x10U, Bytes{0x00});
    patch_u32(section, static_cast<std::size_t>(fde_offset + 4U), 0x1cU);
    expect_error(section, ehframe::ErrorCode::invalid_cie_pointer,
                 "forged CIE pointer");

    Bytes middle = actual_clang_x86_64_eh_frame();
    patch_u32(middle, 0x1cU, 0x18U);
    expect_error(middle, ehframe::ErrorCode::invalid_cie_pointer,
                 "CIE pointer into record middle");
}

void test_leb128_overflow() {
    Bytes body;
    put_u32(body, 0U);
    put_u8(body, 1U);
    put_u8(body, 0U);
    for (unsigned index = 0; index < 10U; ++index) {
        put_u8(body, 0x80U);
    }
    put_u8(body, 0x00U);
    Bytes section;
    append_record(section, body);
    expect_error(section, ehframe::ErrorCode::invalid_leb128,
                 "ULEB128 longer than 10 bytes");

    Bytes uleb_high_body;
    put_u32(uleb_high_body, 0U);
    put_u8(uleb_high_body, 1U);
    put_u8(uleb_high_body, 0U);
    for (unsigned index = 0; index < 9U; ++index) {
        put_u8(uleb_high_body, 0x80U);
    }
    put_u8(uleb_high_body, 0x02U);
    Bytes uleb_high_section;
    append_record(uleb_high_section, uleb_high_body);
    expect_error(uleb_high_section, ehframe::ErrorCode::invalid_leb128,
                 "ULEB128 high-bit overflow");

    Bytes sleb_body;
    put_u32(sleb_body, 0U);
    put_u8(sleb_body, 1U);
    put_u8(sleb_body, 0U);
    put_uleb(sleb_body, 1U);
    for (unsigned index = 0; index < 9U; ++index) {
        put_u8(sleb_body, 0x80U);
    }
    put_u8(sleb_body, 0x01U);
    Bytes sleb_section;
    append_record(sleb_section, sleb_body);
    expect_error(sleb_section, ehframe::ErrorCode::invalid_leb128,
                 "SLEB128 high-bit overflow");
}

void test_restore_state_underflow() {
    Bytes section;
    CieOptions cie;
    append_cie(section, cie);
    append_fde(section, 0U, cie, 0x1000U, 0x10U, Bytes{0x0b});
    expect_error(section, ehframe::ErrorCode::state_stack_underflow,
                 "restore_state underflow");
}

void test_register_and_offset_overflow() {
    Bytes section;
    CieOptions cie;
    append_cie(section, cie);
    append_fde(section, 0U, cie, 0x1000U, 0x10U,
               Bytes{0x0c, 0x11, 0x08});
    expect_error(section, ehframe::ErrorCode::invalid_register,
                 "CFA register outside x86-64 set");

    Bytes offset_section;
    append_cie(offset_section, cie);
    Bytes instructions;
    put_u8(instructions, 0x12);
    put_uleb(instructions, 7U);
    put_sleb(instructions, std::numeric_limits<std::int64_t>::min());
    append_fde(offset_section, 0U, cie, 0x1000U, 0x10U, instructions);
    expect_error(offset_section, ehframe::ErrorCode::arithmetic_overflow,
                 "negative CFA offset wrap");
}

void test_expression_attacks() {
    CieOptions cie;
    Bytes loop_section;
    append_cie(loop_section, cie);
    append_fde(loop_section, 0U, cie, 0x1000U, 0x10U,
               cfa_expression({0x2f, 0xfd, 0xff}));
    expect_error(loop_section, ehframe::ErrorCode::expression_loop,
                 "DW_OP_skip loop");

    Bytes bra_loop_section;
    append_cie(bra_loop_section, cie);
    append_fde(bra_loop_section, 0U, cie, 0x1000U, 0x10U,
               cfa_expression({0x30, 0x28, 0xfd, 0xff}));
    expect_error(bra_loop_section, ehframe::ErrorCode::expression_loop,
                 "DW_OP_bra loop");

    Bytes underflow_section;
    append_cie(underflow_section, cie);
    append_fde(underflow_section, 0U, cie, 0x1000U, 0x10U,
               register_expression(0x10, 16U, {0x1a}));
    expect_error(underflow_section, ehframe::ErrorCode::expression_stack_underflow,
                 "DWARF expression stack underflow");

    Bytes deref_section;
    append_cie(deref_section, cie);
    append_fde(deref_section, 0U, cie, 0x1000U, 0x10U,
               val_expression(16U, {0x30, 0x06}));
    expect_error(deref_section, ehframe::ErrorCode::expression_deref_unsafe,
                 "deref of non-stack address");

    Bytes branch_target_section;
    append_cie(branch_target_section, cie);
    append_fde(branch_target_section, 0U, cie, 0x1000U, 0x10U,
               cfa_expression({0x2f, 0xff, 0xff}));
    expect_error(branch_target_section,
                 ehframe::ErrorCode::expression_branch_target,
                 "branch into operand");
}

void test_expression_limits_and_valid_paths() {
    CieOptions cie;
    Bytes stack_section;
    append_cie(stack_section, cie);
    append_fde(stack_section, 0U, cie, 0x1000U, 0x10U,
               cfa_expression({0x30, 0x31, 0x32, 0x33, 0x34}));
    ehframe::Limits stack_limits;
    stack_limits.max_expression_stack = 4U;
    const ehframe::AuditReport stack_report = ehframe::audit_eh_frame(
        ehframe::ByteView(stack_section.data(), stack_section.size()),
        stack_limits);
    CHECK(!stack_report.ok());
    CHECK(stack_report.first_error() != nullptr);
    CHECK(stack_report.first_error()->code ==
          ehframe::ErrorCode::expression_stack_overflow);

    ehframe::Limits instruction_limits;
    instruction_limits.max_expression_instructions = 3U;
    const ehframe::AuditReport instruction_report = ehframe::audit_eh_frame(
        ehframe::ByteView(stack_section.data(), stack_section.size()),
        instruction_limits);
    CHECK(!instruction_report.ok());
    CHECK(instruction_report.first_error() != nullptr);
    CHECK(instruction_report.first_error()->code ==
          ehframe::ErrorCode::expression_instruction_limit);

    Bytes safe_section;
    append_cie(safe_section, cie);
    append_fde(safe_section, 0U, cie, 0x1000U, 0x10U,
               cfa_expression({0x77, 0x78, 0x06}));
    const ehframe::AuditReport safe_report = ehframe::audit_eh_frame(
        ehframe::ByteView(safe_section.data(), safe_section.size()));
    CHECK(safe_report.ok());
    if (!safe_report.ok()) {
        const ehframe::Diagnostic* error = safe_report.first_error();
        std::fprintf(stderr, "safe expression error: %s (%s)\n",
                     ehframe::error_code_name(error->code), error->detail.c_str());
    }

    Bytes forward_section;
    append_cie(forward_section, cie);
    append_fde(forward_section, 0U, cie, 0x1000U, 0x10U,
               cfa_expression({0x31, 0x32, 0x28, 0x02, 0x00, 0x33, 0x13}));
    const ehframe::AuditReport forward_report = ehframe::audit_eh_frame(
        ehframe::ByteView(forward_section.data(), forward_section.size()));
    CHECK(forward_report.ok());
    if (!forward_report.ok()) {
        const ehframe::Diagnostic* error = forward_report.first_error();
        std::fprintf(stderr, "forward expression error: %s (%s)\n",
                     ehframe::error_code_name(error->code), error->detail.c_str());
    }
}

void test_pc_wrap_and_length_bounds() {
    Bytes section;
    CieOptions cie;
    cie.fde_encoding = 0x00U;
    append_cie(section, cie);
    append_fde(section, 0U, cie,
               std::numeric_limits<std::uint64_t>::max() - 0x10U, 0x20U,
               Bytes{0x00});
    expect_error(section, ehframe::ErrorCode::invalid_pc_range,
                 "PC begin plus range wrap");

    Bytes length_section;
    put_u32(length_section, 0x1000U);
    append(length_section, {0x00, 0x00, 0x00, 0x00});
    expect_error(length_section, ehframe::ErrorCode::invalid_length,
                 "record length past section");
}

void test_truncated_extended_length() {
    Bytes section;
    put_u32(section, 0xffffffffU);
    put_u32(section, 0U);
    expect_error(section, ehframe::ErrorCode::truncated,
                 "truncated 64-bit length");
}

void test_mutation_robustness() {
    const Bytes seed = actual_clang_x86_64_eh_frame();
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;
    for (unsigned iteration = 0; iteration < 5000U; ++iteration) {
        Bytes section = seed;
        state ^= state << 13U;
        state ^= state >> 7U;
        state ^= state << 17U;
        const std::size_t mutation_count =
            1U + static_cast<std::size_t>(state % 5U);
        for (std::size_t index = 0; index < mutation_count; ++index) {
            state ^= state << 13U;
            state ^= state >> 7U;
            state ^= state << 17U;
            const std::size_t position =
                static_cast<std::size_t>(state % section.size());
            section[position] = static_cast<std::uint8_t>(state >> 32U);
        }
        state ^= state << 13U;
        state ^= state >> 7U;
        state ^= state << 17U;
        const std::size_t length =
            static_cast<std::size_t>(state % (section.size() + 1U));
        const ehframe::AuditReport report = ehframe::audit_eh_frame(
            ehframe::ByteView(section.data(), length));
        (void)report;
    }
}

}

int main() {
    test_actual_clang_eh_frame();
    test_gcc_style_zplr();
    test_version_three_cie();
    test_extended_length();
    test_forged_cie_pointer();
    test_leb128_overflow();
    test_restore_state_underflow();
    test_register_and_offset_overflow();
    test_expression_attacks();
    test_expression_limits_and_valid_paths();
    test_pc_wrap_and_length_bounds();
    test_truncated_extended_length();
    test_mutation_robustness();

    if (failures != 0) {
        std::fprintf(stderr, "%d test failure(s)\n", failures);
        return 1;
    }
    std::printf("all eh_frame audit tests passed\n");
    return 0;
}
