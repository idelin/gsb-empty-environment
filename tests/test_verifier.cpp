#include "ebpf_guard/verifier.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_check_count = 0;
int g_failure_count = 0;

void check_condition(bool condition, const char* expression, const char* file, int line) {
    ++g_check_count;
    if (!condition) {
        ++g_failure_count;
        std::cerr << "CHECK FAILED at " << file << ':' << line << ": " << expression << '\n';
    }
}

#define CHECK(condition) check_condition((condition), #condition, __FILE__, __LINE__)

using namespace ebpf_guard;

void append_instructions(std::vector<Instruction>& program,
                         const std::vector<Instruction>& extra) {
    program.insert(program.end(), extra.begin(), extra.end());
}

void check_valid(const Report& report) {
    if (!report.valid) {
        std::cerr << "Expected valid program, got " << report.issues.size()
                  << " issue(s):\n";
        for (const Issue& issue : report.issues) {
            std::cerr << "  slot " << issue.instruction << " "
                      << error_code_name(issue.code) << ": " << issue.message << '\n';
        }
    }
    CHECK(report.valid);
}

void check_first_code(const Report& report, ErrorCode expected) {
    CHECK(!report.valid);
    if (report.issues.empty()) {
        std::cerr << "Expected issue " << error_code_name(expected)
                  << " but report contained no issues\n";
        CHECK(false);
        return;
    }
    if (report.issues[0].code != expected) {
        std::cerr << "Expected first error " << error_code_name(expected)
                  << ", got " << error_code_name(report.issues[0].code)
                  << " at slot " << report.issues[0].instruction << ": "
                  << report.issues[0].message << '\n';
    }
    CHECK(report.issues[0].code == expected);
}

Options map_options(std::int32_t key, std::uint64_t value_size) {
    Options options;
    options.map_value_sizes[key] = value_size;
    return options;
}

void test_legal_map_boundary_access() {
    Options options = map_options(1, 16);
    std::vector<Instruction> program;
    append_instructions(program, make_ld_imm64(1, 1, BPF_PSEUDO_MAP_FD));
    program.push_back(mov64_reg(2, 1));
    program.push_back(load_mem(BPF_W, 0, 2, 0));
    program.push_back(alu64_k(BPF_ALU_MOV, 0, 0));
    program.push_back(exit_insn());
    Report report = verify_program(program, options);
    check_valid(report);
    CHECK(report.cfg.nodes.size() == 5U);

    Options exact_options = map_options(7, 8);
    std::vector<Instruction> exact_boundary;
    append_instructions(exact_boundary, make_ld_imm64(1, 7, BPF_PSEUDO_MAP_FD));
    exact_boundary.push_back(mov64_reg(2, 1));
    exact_boundary.push_back(alu64_k(BPF_ALU_ADD, 2, 4));
    exact_boundary.push_back(load_mem(BPF_W, 0, 2, 0));
    exact_boundary.push_back(alu64_k(BPF_ALU_MOV, 0, 0));
    exact_boundary.push_back(exit_insn());
    check_valid(verify_program(exact_boundary, exact_options));

    std::vector<Instruction> full_width;
    append_instructions(full_width, make_ld_imm64(1, 7, BPF_PSEUDO_MAP_FD));
    full_width.push_back(mov64_reg(2, 1));
    full_width.push_back(load_mem(BPF_DW, 0, 2, 0));
    full_width.push_back(alu64_k(BPF_ALU_MOV, 0, 0));
    full_width.push_back(exit_insn());
    check_valid(verify_program(full_width, exact_options));
}

void test_cfg_loop_and_wide_targets() {
    std::vector<Instruction> loop{
        alu64_k(BPF_ALU_MOV, 0, 0),
        ja(-2),
        exit_insn(),
    };
    check_first_code(verify_program(loop), ErrorCode::ControlFlowLoop);

    std::vector<Instruction> wide_branch =
        make_ld_imm64(0, 0x1122334455667788ULL, 0);
    wide_branch.push_back(ja(-2));
    wide_branch.push_back(exit_insn());
    check_first_code(verify_program(wide_branch), ErrorCode::JumpIntoWideInstruction);

    std::vector<Instruction> out_of_range{ja(10)};
    check_first_code(verify_program(out_of_range), ErrorCode::InvalidJumpTarget);

    std::vector<Instruction> missing_exit{alu64_k(BPF_ALU_MOV, 0, 0)};
    check_first_code(verify_program(missing_exit), ErrorCode::MissingExit);
}

void test_uninitialized_stack_read() {
    std::vector<Instruction> uninitialized{
        load_mem(BPF_W, 0, 10, -4),
        exit_insn(),
    };
    check_first_code(verify_program(uninitialized),
                     ErrorCode::UninitializedStackRead);

    std::vector<Instruction> initialized{
        store_mem_imm(BPF_W, 10, -4, 0x12345678),
        load_mem(BPF_W, 0, 10, -4),
        alu64_k(BPF_ALU_MOV, 0, 0),
        exit_insn(),
    };
    check_valid(verify_program(initialized));

    std::vector<Instruction> bad_stack_bounds{
        load_mem(BPF_W, 0, 10, -516),
        exit_insn(),
    };
    check_first_code(verify_program(bad_stack_bounds), ErrorCode::InvalidStackAccess);

    std::vector<Instruction> misaligned_stack{
        load_mem(BPF_W, 0, 10, -5),
        exit_insn(),
    };
    check_first_code(verify_program(misaligned_stack), ErrorCode::InvalidAlignment);
}

void test_alu32_boundary_tracking() {
    struct Case {
        const char* name;
        std::int32_t initial;
        std::uint8_t operation;
        std::int32_t immediate;
    };
    const Case cases[] = {
        {"AND", static_cast<std::int32_t>(0x000000ffU), BPF_ALU_AND,
         static_cast<std::int32_t>(0xfffffff0U)},
        {"OR", 0, BPF_ALU_OR, 0x10},
        {"XOR", static_cast<std::int32_t>(0x0000001fU), BPF_ALU_XOR, 0x0f},
        {"LSH", 1, BPF_ALU_LSH, 4},
        {"RSH", static_cast<std::int32_t>(0x00000100U), BPF_ALU_RSH, 4},
        {"ARSH", static_cast<std::int32_t>(0xfffffff0U), BPF_ALU_ARSH, 4},
    };
    const Options options = map_options(1, 8);
    for (const Case& test_case : cases) {
        std::vector<Instruction> program;
        append_instructions(program, make_ld_imm64(1, 1, BPF_PSEUDO_MAP_FD));
        program.push_back(mov64_reg(2, 1));
        program.push_back(alu32_k(BPF_ALU_MOV, 3, test_case.initial));
        program.push_back(alu32_k(test_case.operation, 3, test_case.immediate));
        program.push_back(alu64_x(BPF_ALU_ADD, 2, 3));
        program.push_back(load_mem(BPF_W, 0, 2, 0));
        program.push_back(alu64_k(BPF_ALU_MOV, 0, 0));
        program.push_back(exit_insn());
        Report report = verify_program(program, options);
        if (report.valid || report.issues.empty() ||
            report.issues[0].code != ErrorCode::InvalidMapAccess) {
            std::cerr << "ALU32 case " << test_case.name << " was not blocked correctly\n";
            if (!report.issues.empty()) {
                std::cerr << "  " << error_code_name(report.issues[0].code) << ": "
                          << report.issues[0].message << '\n';
            }
        }
        CHECK(!report.valid);
        CHECK(!report.issues.empty());
        CHECK(report.issues[0].code == ErrorCode::InvalidMapAccess);
    }

    Options safe_options = map_options(1, 32);
    std::vector<Instruction> coherent;
    append_instructions(coherent, make_ld_imm64(1, 1, BPF_PSEUDO_MAP_FD));
    coherent.push_back(mov64_reg(2, 1));
    coherent.push_back(alu32_k(BPF_ALU_MOV, 3, 4));
    coherent.push_back(alu32_k(BPF_ALU_AND, 3,
                               static_cast<std::int32_t>(0xfffffffcU)));
    coherent.push_back(alu64_x(BPF_ALU_ADD, 2, 3));
    coherent.push_back(load_mem(BPF_W, 0, 2, 0));
    coherent.push_back(alu64_k(BPF_ALU_MOV, 0, 0));
    coherent.push_back(exit_insn());
    check_valid(verify_program(coherent, safe_options));
}

void test_branch_narrowing() {
    Options options = map_options(1, 16);
    std::vector<Instruction> program;
    append_instructions(program, make_ld_imm64(1, 1, BPF_PSEUDO_MAP_FD));
    program.push_back(mov64_reg(2, 1));
    program.push_back(alu64_k(BPF_ALU_MOV, 3, 4));
    program.push_back(jump_k(BPF_JLT, 3, 0, 8));
    program.push_back(alu64_x(BPF_ALU_ADD, 2, 3));
    program.push_back(load_mem(BPF_W, 0, 2, 0));
    program.push_back(alu64_k(BPF_ALU_MOV, 0, 0));
    program.push_back(exit_insn());
    check_valid(verify_program(program, options));

    std::vector<Instruction> signed_branch;
    append_instructions(signed_branch, make_ld_imm64(1, 1, BPF_PSEUDO_MAP_FD));
    signed_branch.push_back(mov64_reg(2, 1));
    signed_branch.push_back(alu64_k(BPF_ALU_MOV, 3, 0));
    signed_branch.push_back(jump_k(BPF_JSGT, 3, 0, -1));
    signed_branch.push_back(alu64_k(BPF_ALU_MOV, 0, 0));
    signed_branch.push_back(exit_insn());
    check_valid(verify_program(signed_branch, options));
}

void test_out_of_bounds_pointer_arithmetic() {
    Options options = map_options(1, 8);
    std::vector<Instruction> arithmetic_oob;
    append_instructions(arithmetic_oob, make_ld_imm64(1, 1, BPF_PSEUDO_MAP_FD));
    arithmetic_oob.push_back(mov64_reg(2, 1));
    arithmetic_oob.push_back(alu64_k(BPF_ALU_ADD, 2, 9));
    arithmetic_oob.push_back(load_mem(BPF_W, 0, 2, 0));
    arithmetic_oob.push_back(exit_insn());
    check_first_code(verify_program(arithmetic_oob, options),
                     ErrorCode::InvalidMapAccess);

    std::vector<Instruction> one_past_end;
    append_instructions(one_past_end, make_ld_imm64(1, 1, BPF_PSEUDO_MAP_FD));
    one_past_end.push_back(mov64_reg(2, 1));
    one_past_end.push_back(alu64_k(BPF_ALU_ADD, 2, 8));
    one_past_end.push_back(alu64_k(BPF_ALU_MOV, 0, 0));
    one_past_end.push_back(exit_insn());
    check_first_code(verify_program(one_past_end, options),
                     ErrorCode::InvalidMapAccess);

    std::vector<Instruction> access_oob;
    append_instructions(access_oob, make_ld_imm64(1, 1, BPF_PSEUDO_MAP_FD));
    access_oob.push_back(mov64_reg(2, 1));
    access_oob.push_back(alu64_k(BPF_ALU_ADD, 2, 4));
    access_oob.push_back(load_mem(BPF_DW, 0, 2, 0));
    access_oob.push_back(exit_insn());
    check_first_code(verify_program(access_oob, options),
                     ErrorCode::InvalidMapAccess);

    std::vector<Instruction> stack_pointer_oob{
        mov64_reg(2, 10),
        alu64_k(BPF_ALU_ADD, 2, -513),
        exit_insn(),
    };
    check_first_code(verify_program(stack_pointer_oob),
                     ErrorCode::InvalidStackAccess);
}

void test_pointer_leak_and_frame_pointer() {
    std::vector<Instruction> context_return{
        mov64_reg(0, 1),
        exit_insn(),
    };
    check_first_code(verify_program(context_return), ErrorCode::PointerLeak);

    Options options = map_options(1, 16);
    std::vector<Instruction> map_return =
        make_ld_imm64(0, 1, BPF_PSEUDO_MAP_FD);
    map_return.push_back(exit_insn());
    check_first_code(verify_program(map_return, options), ErrorCode::PointerLeak);

    std::vector<Instruction> map_store_leak;
    append_instructions(map_store_leak, make_ld_imm64(1, 1, BPF_PSEUDO_MAP_FD));
    map_store_leak.push_back(mov64_reg(2, 1));
    map_store_leak.push_back(store_mem_reg(BPF_DW, 2, 1, 0));
    map_store_leak.push_back(alu64_k(BPF_ALU_MOV, 0, 0));
    map_store_leak.push_back(exit_insn());
    check_first_code(verify_program(map_store_leak, options),
                     ErrorCode::PointerLeak);

    std::vector<Instruction> modify_r10{
        alu64_k(BPF_ALU_MOV, 10, 0),
        exit_insn(),
    };
    check_first_code(verify_program(modify_r10),
                     ErrorCode::ReadOnlyFramePointer);
}

void test_wide_instruction_decoder() {
    const std::vector<Instruction> logical =
        make_ld_imm64(3, 0xdeadbeefcafef00dULL, 0);
    std::vector<std::uint64_t> words;
    words.reserve(logical.size());
    for (const Instruction& instruction : logical) {
        std::uint64_t word = static_cast<std::uint64_t>(instruction.code);
        word |= static_cast<std::uint64_t>(instruction.dst) << 8;
        word |= static_cast<std::uint64_t>(instruction.src) << 12;
        word |= static_cast<std::uint64_t>(static_cast<std::uint16_t>(instruction.offset)) << 16;
        word |= static_cast<std::uint64_t>(static_cast<std::uint32_t>(instruction.immediate)) << 32;
        words.push_back(word);
    }
    const std::vector<Instruction> decoded = decode_words(words);
    CHECK(decoded.size() == logical.size());
    CHECK(decoded[0].code == BPF_LD_IMM64);
    CHECK(decoded[0].dst == 3);
    CHECK(decoded[0].immediate == logical[0].immediate);
    CHECK(decoded[1].immediate == logical[1].immediate);

    std::vector<std::uint8_t> bytes;
    bytes.reserve(words.size() * 8U);
    for (std::uint64_t word : words) {
        for (unsigned byte = 0; byte < 8; ++byte) {
            bytes.push_back(static_cast<std::uint8_t>((word >> (byte * 8U)) & 0xffU));
        }
    }
    const std::vector<Instruction> decoded_bytes = decode_bytes(bytes);
    CHECK(decoded_bytes.size() == decoded.size());
    CHECK(decoded_bytes[1].immediate == logical[1].immediate);
}

#define RUN_TEST(test_function)                                                      \
    do {                                                                             \
        const int before = g_failure_count;                                         \
        std::cout << "Running " #test_function "...\n";                             \
        test_function();                                                             \
        if (g_failure_count == before) {                                             \
            std::cout << "  PASS\n";                                                 \
        } else {                                                                     \
            std::cout << "  FAIL\n";                                                 \
        }                                                                            \
    } while (0)

} // namespace

int main() {
    RUN_TEST(test_legal_map_boundary_access);
    RUN_TEST(test_cfg_loop_and_wide_targets);
    RUN_TEST(test_uninitialized_stack_read);
    RUN_TEST(test_alu32_boundary_tracking);
    RUN_TEST(test_branch_narrowing);
    RUN_TEST(test_out_of_bounds_pointer_arithmetic);
    RUN_TEST(test_pointer_leak_and_frame_pointer);
    RUN_TEST(test_wide_instruction_decoder);

    std::cout << "\nChecks: " << g_check_count << ", failures: " << g_failure_count << '\n';
    return g_failure_count == 0 ? 0 : 1;
}
