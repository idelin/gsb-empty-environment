#ifndef EBPF_XDP_VERIFIER_HPP
#define EBPF_XDP_VERIFIER_HPP

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

// The in-memory representation is the stable eBPF instruction ABI: one
// instruction occupies exactly eight bytes.  When the Linux UAPI header is
// included first, reuse its definition instead of redefining the type.
#if !defined(_LINUX_BPF_H)
struct bpf_insn {
    std::uint8_t code;
    std::uint8_t dst_reg : 4;
    std::uint8_t src_reg : 4;
    std::int16_t off;
    std::int32_t imm;
};
#endif

static_assert(sizeof(bpf_insn) == 8, "bpf_insn must use the 64-bit eBPF ABI");

namespace ebpf::xdp {

constexpr std::uint64_t kDefaultMaxPacketOffset = 65535U;

struct Options {
    std::uint64_t max_packet_offset = kDefaultMaxPacketOffset;
    std::size_t max_issues = 32U;
};

enum class ErrorCode {
    InvalidProgram,
    InvalidInstruction,
    InvalidRegister,
    InvalidJump,
    ControlFlowCycle,
    UninitializedRegister,
    UnsupportedInstruction,
    InvalidContextAccess,
    ContextWrite,
    StackOutOfBounds,
    StackMisaligned,
    StackUninitialized,
    TypeMismatch,
    PacketAccessOutOfBounds,
    PointerArithmetic,
    PointerArithmeticOverflow,
    TruncatedPointerComparison,
    StalePacketState,
    HelperNotAllowed,
    PacketStateMismatch,
};

const char* error_code_name(ErrorCode code) noexcept;

struct Issue {
    ErrorCode code = ErrorCode::InvalidProgram;
    std::size_t pc = 0U;
    std::string message;
};

struct Result {
    bool ok = false;
    std::vector<Issue> issues;

    explicit operator bool() const noexcept { return ok; }
    bool valid() const noexcept { return ok; }
    const Issue* first_error() const noexcept {
        return issues.empty() ? nullptr : &issues.front();
    }
};

class XdpVerifier {
public:
    explicit XdpVerifier(Options options = Options{});

    Result verify(const bpf_insn* instructions, std::size_t count) const;
    Result verify(std::initializer_list<bpf_insn> instructions) const;
    Result verify(const std::vector<bpf_insn>& instructions) const;

private:
    Options options_;
};

Result verify(const bpf_insn* instructions, std::size_t count,
              Options options = Options{});
Result verify(const std::vector<bpf_insn>& instructions,
              Options options = Options{});

using VerificationIssue = Issue;
using VerificationResult = Result;

}  // namespace ebpf::xdp

// Convenience aliases for admission services that prefer a global entry point.
inline ebpf::xdp::Result verify_xdp_program(
    const bpf_insn* instructions, std::size_t count,
    ebpf::xdp::Options options = ebpf::xdp::Options{}) {
    return ebpf::xdp::verify(instructions, count, options);
}

#endif  // EBPF_XDP_VERIFIER_HPP
