#include "ebpf/xdp_verifier.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr std::uint8_t kAlu64 = 0x07U;
constexpr std::uint8_t kJmp = 0x05U;
constexpr std::uint8_t kJmp32 = 0x06U;
constexpr std::uint8_t kLdx = 0x01U;
constexpr std::uint8_t kSt = 0x02U;
constexpr std::uint8_t kStx = 0x03U;
constexpr std::uint8_t kMem = 0x60U;
constexpr std::uint8_t kW = 0x00U;
constexpr std::uint8_t kH = 0x08U;
constexpr std::uint8_t kB = 0x10U;
constexpr std::uint8_t kDw = 0x18U;
constexpr std::uint8_t kSource = 0x08U;

constexpr std::uint8_t kAdd = 0x00U;
constexpr std::uint8_t kMov = 0xb0U;
constexpr std::uint8_t kAnd = 0x50U;
constexpr std::uint8_t kLsh = 0x60U;
constexpr std::uint8_t kJgt = 0x20U;
constexpr std::uint8_t kJne = 0x50U;
constexpr std::uint8_t kJa = 0x00U;
constexpr std::uint8_t kCall = 0x80U;
constexpr std::uint8_t kExit = 0x90U;

bpf_insn insn(std::uint8_t code, std::uint8_t dst = 0U,
              std::uint8_t src = 0U, std::int16_t off = 0,
              std::int32_t imm = 0) {
    bpf_insn result{};
    result.code = code;
    result.dst_reg = dst;
    result.src_reg = src;
    result.off = off;
    result.imm = imm;
    return result;
}

std::uint8_t ldx_code(std::uint8_t size) {
    return static_cast<std::uint8_t>(kLdx | kMem | size);
}

std::uint8_t stx_code(std::uint8_t size) {
    return static_cast<std::uint8_t>(kStx | kMem | size);
}

std::uint8_t st_code(std::uint8_t size) {
    return static_cast<std::uint8_t>(kSt | kMem | size);
}

bpf_insn mov_reg(std::uint8_t dst, std::uint8_t src) {
    return insn(static_cast<std::uint8_t>(kAlu64 | kMov | kSource), dst, src);
}

bpf_insn mov_imm(std::uint8_t dst, std::int32_t value) {
    return insn(static_cast<std::uint8_t>(kAlu64 | kMov), dst, 0U, 0, value);
}

bpf_insn add_imm(std::uint8_t dst, std::int32_t value) {
    return insn(static_cast<std::uint8_t>(kAlu64 | kAdd), dst, 0U, 0, value);
}

bpf_insn add_reg(std::uint8_t dst, std::uint8_t src) {
    return insn(static_cast<std::uint8_t>(kAlu64 | kAdd | kSource), dst, src);
}

bpf_insn and_imm(std::uint8_t dst, std::int32_t value) {
    return insn(static_cast<std::uint8_t>(kAlu64 | kAnd), dst, 0U, 0, value);
}

bpf_insn lsh_imm(std::uint8_t dst, std::int32_t value) {
    return insn(static_cast<std::uint8_t>(kAlu64 | kLsh), dst, 0U, 0, value);
}

bpf_insn ldx(std::uint8_t size, std::uint8_t dst, std::uint8_t src,
             std::int16_t off) {
    return insn(ldx_code(size), dst, src, off);
}

bpf_insn stx(std::uint8_t size, std::uint8_t dst, std::uint8_t src,
             std::int16_t off) {
    return insn(stx_code(size), dst, src, off);
}

bpf_insn st(std::uint8_t size, std::uint8_t dst, std::int16_t off,
            std::int32_t imm) {
    return insn(st_code(size), dst, 0U, off, imm);
}

bpf_insn jump_imm(std::uint8_t cls, std::uint8_t op, std::uint8_t dst,
                  std::int32_t imm, std::int16_t off) {
    return insn(static_cast<std::uint8_t>(cls | op), dst, 0U, off, imm);
}

bpf_insn jump_reg(std::uint8_t cls, std::uint8_t op, std::uint8_t dst,
                  std::uint8_t src, std::int16_t off) {
    return insn(static_cast<std::uint8_t>(cls | op | kSource), dst, src, off);
}

bpf_insn jump_always(std::int16_t off) {
    return insn(static_cast<std::uint8_t>(kJmp | kJa), 0U, 0U, off);
}

bpf_insn call(std::int32_t helper) {
    return insn(static_cast<std::uint8_t>(kJmp | kCall), 0U, 0U, 0, helper);
}

bpf_insn exit_insn() {
    return insn(static_cast<std::uint8_t>(kJmp | kExit));
}

bool has_issue(const ebpf::xdp::Result& result, ebpf::xdp::ErrorCode code) {
    for (const ebpf::xdp::Issue& issue : result.issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

int failures = 0;

void expect_valid(const std::string& name, const std::vector<bpf_insn>& program) {
    const ebpf::xdp::Result result = ebpf::xdp::verify(program);
    if (!result.ok) {
        ++failures;
        std::fprintf(stderr, "FAIL %s: expected valid, got", name.c_str());
        for (const ebpf::xdp::Issue& issue : result.issues) {
            std::fprintf(stderr, " [%s @ %zu: %s]",
                         ebpf::xdp::error_code_name(issue.code), issue.pc,
                         issue.message.c_str());
        }
        std::fprintf(stderr, "\n");
    }
}

void expect_error(const std::string& name, const std::vector<bpf_insn>& program,
                  ebpf::xdp::ErrorCode code) {
    const ebpf::xdp::Result result = ebpf::xdp::verify(program);
    if (result.ok || !has_issue(result, code)) {
        ++failures;
        std::fprintf(stderr, "FAIL %s: expected %s, got", name.c_str(),
                     ebpf::xdp::error_code_name(code));
        if (result.ok) {
            std::fprintf(stderr, " valid program");
        } else {
            for (const ebpf::xdp::Issue& issue : result.issues) {
                std::fprintf(stderr, " [%s @ %zu: %s]",
                             ebpf::xdp::error_code_name(issue.code), issue.pc,
                             issue.message.c_str());
            }
        }
        std::fprintf(stderr, "\n");
    }
}

std::vector<bpf_insn> packet_header() {
    return {
        mov_reg(6U, 1U),
        ldx(kW, 2U, 6U, 0),
        ldx(kW, 3U, 6U, 4),
    };
}

void test_valid_ethernet_ipv4_tcp() {
    std::vector<bpf_insn> program = packet_header();
    program.push_back(mov_reg(4U, 2U));
    program.push_back(add_imm(4U, 14));
    program.push_back(jump_reg(kJmp, kJgt, 4U, 3U, 13));
    program.push_back(ldx(kH, 5U, 2U, 12));
    program.push_back(jump_imm(kJmp, kJne, 5U, 8, 11));
    program.push_back(mov_reg(4U, 2U));
    program.push_back(add_imm(4U, 24));
    program.push_back(jump_reg(kJmp, kJgt, 4U, 3U, 8));
    program.push_back(ldx(kB, 5U, 2U, 23));
    program.push_back(jump_imm(kJmp, kJne, 5U, 6, 6));
    program.push_back(mov_reg(4U, 2U));
    program.push_back(add_imm(4U, 54));
    program.push_back(jump_reg(kJmp, kJgt, 4U, 3U, 3));
    program.push_back(ldx(kH, 5U, 2U, 34));
    program.push_back(ldx(kH, 0U, 2U, 36));
    program.push_back(jump_imm(kJmp, kJne, 5U, 80, 0));
    program.push_back(mov_imm(0U, 2));
    program.push_back(exit_insn());
    expect_valid("Ethernet+IPv4+TCP filter", program);
}

void test_missing_bound() {
    std::vector<bpf_insn> program = packet_header();
    program.push_back(ldx(kB, 0U, 2U, 0));
    program.push_back(exit_insn());
    expect_error("missing packet bound", program,
                 ebpf::xdp::ErrorCode::PacketAccessOutOfBounds);
}

void test_jmp32_pointer_truncation() {
    std::vector<bpf_insn> program = packet_header();
    program.push_back(mov_reg(4U, 2U));
    program.push_back(add_imm(4U, 14));
    program.push_back(jump_reg(kJmp32, kJgt, 4U, 3U, 1));
    program.push_back(ldx(kB, 0U, 2U, 0));
    program.push_back(exit_insn());
    expect_error("JMP32 pointer truncation", program,
                 ebpf::xdp::ErrorCode::TruncatedPointerComparison);
}

void test_stale_pointer_after_adjust_head() {
    std::vector<bpf_insn> program = packet_header();
    program.push_back(mov_reg(7U, 2U));
    program.push_back(mov_reg(4U, 2U));
    program.push_back(add_imm(4U, 14));
    program.push_back(jump_reg(kJmp, kJgt, 4U, 3U, 4));
    program.push_back(mov_reg(1U, 6U));
    program.push_back(mov_imm(2U, 0));
    program.push_back(call(44));
    program.push_back(ldx(kB, 0U, 7U, 0));
    program.push_back(exit_insn());
    expect_error("stale packet pointer after adjust_head", program,
                 ebpf::xdp::ErrorCode::StalePacketState);

    std::vector<bpf_insn> stale_end = {
        mov_reg(6U, 1U),
        mov_imm(0U, 2),
        ldx(kW, 2U, 6U, 0),
        ldx(kW, 3U, 6U, 4),
        mov_reg(7U, 3U),
        mov_reg(1U, 6U),
        mov_imm(2U, 0),
        call(44),
        ldx(kW, 2U, 6U, 0),
        mov_reg(4U, 2U),
        add_imm(4U, 14),
        jump_reg(kJmp, kJgt, 4U, 7U, 0),
        exit_insn(),
    };
    expect_error("stale packet end after adjust_head", stale_end,
                 ebpf::xdp::ErrorCode::StalePacketState);

    std::vector<bpf_insn> stale_tail = {
        mov_reg(6U, 1U),
        ldx(kW, 7U, 6U, 0),
        mov_reg(1U, 6U),
        mov_imm(2U, 0),
        call(45),
        ldx(kB, 0U, 7U, 0),
        exit_insn(),
    };
    expect_error("stale packet pointer after adjust_tail", stale_tail,
                 ebpf::xdp::ErrorCode::StalePacketState);

    std::vector<bpf_insn> refreshed = {
        mov_reg(6U, 1U),
        mov_imm(0U, 2),
        ldx(kW, 2U, 6U, 0),
        ldx(kW, 3U, 6U, 4),
        mov_reg(1U, 6U),
        mov_imm(2U, 0),
        call(44),
        ldx(kW, 4U, 6U, 0),
        ldx(kW, 5U, 6U, 4),
        mov_reg(7U, 4U),
        add_imm(7U, 14),
        jump_reg(kJmp, kJgt, 7U, 5U, 1),
        ldx(kB, 0U, 4U, 0),
        exit_insn(),
    };
    expect_valid("packet pointers refreshed after adjust_head", refreshed);
}

void test_stack_bounds_and_alignment() {
    std::vector<bpf_insn> out_of_bounds = {
        mov_imm(0U, 0),
        stx(kDw, 10U, 0U, -520),
        exit_insn(),
    };
    expect_error("stack out of bounds", out_of_bounds,
                 ebpf::xdp::ErrorCode::StackOutOfBounds);

    std::vector<bpf_insn> misaligned = {
        mov_imm(0U, 0),
        stx(kW, 10U, 0U, -6),
        exit_insn(),
    };
    expect_error("misaligned stack access", misaligned,
                 ebpf::xdp::ErrorCode::StackMisaligned);

    std::vector<bpf_insn> uninitialized = {
        ldx(kW, 0U, 10U, -8),
        exit_insn(),
    };
    expect_error("uninitialized stack read", uninitialized,
                 ebpf::xdp::ErrorCode::StackUninitialized);

    std::vector<bpf_insn> valid = {
        mov_imm(0U, 7),
        st(kDw, 10U, -8, 7),
        ldx(kDw, 1U, 10U, -8),
        exit_insn(),
    };
    expect_valid("aligned initialized stack slot", valid);
}

void test_pointer_arithmetic_bypasses() {
    std::vector<bpf_insn> valid_variable = packet_header();
    valid_variable.push_back(mov_imm(0U, 2));
    valid_variable.push_back(ldx(kW, 4U, 6U, 12));
    valid_variable.push_back(jump_imm(kJmp, kJgt, 4U, 64, 6));
    valid_variable.push_back(mov_reg(5U, 2U));
    valid_variable.push_back(add_reg(5U, 4U));
    valid_variable.push_back(mov_reg(7U, 5U));
    valid_variable.push_back(add_imm(7U, 4));
    valid_variable.push_back(jump_reg(kJmp, kJgt, 7U, 3U, 1));
    valid_variable.push_back(ldx(kW, 0U, 5U, 0));
    valid_variable.push_back(exit_insn());
    expect_valid("checked variable packet offset", valid_variable);

    std::vector<bpf_insn> computed_variable = packet_header();
    computed_variable.push_back(mov_imm(0U, 2));
    computed_variable.push_back(mov_reg(4U, 2U));
    computed_variable.push_back(add_imm(4U, 14));
    computed_variable.push_back(jump_reg(kJmp, kJgt, 4U, 3U, 11));
    computed_variable.push_back(ldx(kB, 4U, 2U, 0));
    computed_variable.push_back(and_imm(4U, 0x0f));
    computed_variable.push_back(lsh_imm(4U, 2));
    computed_variable.push_back(add_imm(4U, 14));
    computed_variable.push_back(add_imm(4U, 20));
    computed_variable.push_back(mov_reg(5U, 2U));
    computed_variable.push_back(add_reg(5U, 4U));
    computed_variable.push_back(mov_reg(7U, 5U));
    computed_variable.push_back(add_imm(7U, 4));
    computed_variable.push_back(jump_reg(kJmp, kJgt, 7U, 3U, 1));
    computed_variable.push_back(ldx(kW, 0U, 5U, 0));
    computed_variable.push_back(exit_insn());
    expect_valid("computed variable packet offset", computed_variable);

    std::vector<bpf_insn> negative = packet_header();
    negative.push_back(mov_imm(4U, -1));
    negative.push_back(mov_reg(5U, 2U));
    negative.push_back(add_reg(5U, 4U));
    negative.push_back(exit_insn());
    expect_error("negative variable packet offset", negative,
                 ebpf::xdp::ErrorCode::PointerArithmeticOverflow);

    std::vector<bpf_insn> too_large = packet_header();
    too_large.push_back(mov_imm(4U, 65536));
    too_large.push_back(mov_reg(5U, 2U));
    too_large.push_back(add_reg(5U, 4U));
    too_large.push_back(exit_insn());
    expect_error("packet offset above MAX_PACKET_OFF", too_large,
                 ebpf::xdp::ErrorCode::PointerArithmeticOverflow);

    std::vector<bpf_insn> unbounded = packet_header();
    unbounded.push_back(ldx(kW, 4U, 6U, 12));
    unbounded.push_back(add_reg(2U, 4U));
    unbounded.push_back(exit_insn());
    expect_error("unbounded variable packet offset", unbounded,
                 ebpf::xdp::ErrorCode::PointerArithmeticOverflow);

    std::vector<bpf_insn> truly_unbounded = packet_header();
    truly_unbounded.push_back(mov_reg(4U, 2U));
    truly_unbounded.push_back(add_imm(4U, 8));
    truly_unbounded.push_back(jump_reg(kJmp, kJgt, 4U, 3U, 2));
    truly_unbounded.push_back(ldx(kDw, 4U, 2U, 0));
    truly_unbounded.push_back(add_reg(2U, 4U));
    truly_unbounded.push_back(exit_insn());
    expect_error("64-bit unbounded variable packet offset", truly_unbounded,
                 ebpf::xdp::ErrorCode::PointerArithmetic);

    std::vector<bpf_insn> overflowing = packet_header();
    overflowing.push_back(mov_imm(4U, 0x7fffffff));
    overflowing.push_back(add_reg(4U, 4U));
    overflowing.push_back(mov_reg(5U, 2U));
    overflowing.push_back(add_reg(5U, 4U));
    overflowing.push_back(exit_insn());
    expect_error("64-bit pointer arithmetic overflow", overflowing,
                 ebpf::xdp::ErrorCode::PointerArithmeticOverflow);
}

void test_context_is_read_only() {
    std::vector<bpf_insn> program = {
        mov_reg(6U, 1U),
        mov_imm(0U, 0),
        stx(kW, 6U, 0U, 0),
        exit_insn(),
    };
    expect_error("write to xdp_md context", program,
                 ebpf::xdp::ErrorCode::ContextWrite);
}

void test_cfg_rejections() {
    std::vector<bpf_insn> backwards = {
        mov_imm(0U, 0),
        jump_always(-2),
        exit_insn(),
    };
    expect_error("backward CFG edge", backwards,
                 ebpf::xdp::ErrorCode::ControlFlowCycle);

    std::vector<bpf_insn> out_of_range = {
        jump_always(10),
        exit_insn(),
    };
    expect_error("out-of-range jump", out_of_range,
                 ebpf::xdp::ErrorCode::InvalidJump);

    std::vector<bpf_insn> uninitialized = {
        add_imm(0U, 1),
        exit_insn(),
    };
    expect_error("uninitialized register read", uninitialized,
                 ebpf::xdp::ErrorCode::UninitializedRegister);
}

}  // namespace

int main() {
    test_valid_ethernet_ipv4_tcp();
    test_missing_bound();
    test_jmp32_pointer_truncation();
    test_stale_pointer_after_adjust_head();
    test_stack_bounds_and_alignment();
    test_pointer_arithmetic_bypasses();
    test_context_is_read_only();
    test_cfg_rejections();

    if (failures != 0) {
        std::fprintf(stderr, "%d test(s) failed\n", failures);
        return 1;
    }
    std::printf("all eBPF/XDP verifier tests passed\n");
    return 0;
}
