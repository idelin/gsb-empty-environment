// Minimal embeddable usage of the seccomp_verifier library.
//
// Build (from the repository root):
//   clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
//       examples/basic_usage.cpp src/*.cpp -o /tmp/basic_usage
// or build the `seccomp_example` CMake target.

#include "seccomp_verifier/seccomp_bpf.hpp"

#include <cstdio>
#include <vector>

using namespace seccomp_verifier;

namespace {

SockFilter op(std::uint16_t code, std::uint8_t jt, std::uint8_t jf,
              std::uint32_t k) {
    return SockFilter{code, jt, jf, k};
}

} // namespace

int main() {
    // Whitelist: require AUDIT_ARCH_X86_64, reject nr >= 0x40000000, then
    // allow read(0)/write(1)/close(3)/exit(60); everything else is killed.
    // Jump offsets are relative: target = pc + 1 + jt/jf.
    const std::vector<SockFilter> filter = {
        op(static_cast<std::uint16_t>(kBPF_LD | kBPF_W | kBPF_ABS), 0, 0,
           kArchOffset), // 0: A = seccomp_data.arch
        op(static_cast<std::uint16_t>(kBPF_JMP | kBPF_JEQ | kBPF_K),
           0 /*jt -> 2*/, 7 /*jf -> 9*/, kAuditArchX86_64), // 1: arch?
        op(static_cast<std::uint16_t>(kBPF_LD | kBPF_W | kBPF_ABS), 0, 0,
           kNrOffset), // 2: A = seccomp_data.nr
        op(static_cast<std::uint16_t>(kBPF_JMP | kBPF_JGE | kBPF_K),
           5 /*jt -> 9*/, 0 /*jf -> 4*/, kX32SyscallBit), // 3: x32 bit?
        op(static_cast<std::uint16_t>(kBPF_JMP | kBPF_JEQ | kBPF_K),
           3 /*jt -> 8*/, 0 /*jf -> 5*/, 0u), // 4: read
        op(static_cast<std::uint16_t>(kBPF_JMP | kBPF_JEQ | kBPF_K),
           2 /*jt -> 8*/, 0 /*jf -> 6*/, 1u), // 5: write
        op(static_cast<std::uint16_t>(kBPF_JMP | kBPF_JEQ | kBPF_K),
           1 /*jt -> 8*/, 0 /*jf -> 7*/, 3u), // 6: close
        op(static_cast<std::uint16_t>(kBPF_JMP | kBPF_JEQ | kBPF_K),
           0 /*jt -> 8*/, 1 /*jf -> 9*/, 60u), // 7: exit
        op(static_cast<std::uint16_t>(kBPF_RET | kBPF_RVAL_K), 0, 0,
           kSeccompRetAllow),      // 8: SECCOMP_RET_ALLOW
        op(static_cast<std::uint16_t>(kBPF_RET | kBPF_RVAL_K), 0, 0,
           kSeccompRetKillThread), // 9: SECCOMP_RET_KILL
    };

    const Report report = verifyProgram(filter);
    std::printf("summary: %s\n", report.summary().c_str());
    for (const Finding &f : report.findings) {
        std::printf("[%s] %s (index=%zu): %s\n", severityName(f.severity),
                    f.codeName.c_str(), f.instructionIndex, f.message.c_str());
    }
    std::printf("verdict: %s\n", report.accepted() ? "ACCEPT" : "REJECT");
    return report.accepted() ? 0 : 1;
}
