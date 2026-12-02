#include "seccomp_bpf/seccomp_bpf.h"

#include <cstdio>
#include <vector>

using namespace seccomp_bpf;

namespace {

int g_checks = 0;
int g_failures = 0;
const char* g_group = "";

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failures;                                               \
            std::printf("  FAIL [%s] line %d: %s\n", g_group, __LINE__, \
                        #cond);                                         \
        }                                                               \
    } while (0)

#define CHECK_VERIFY(prog, expected)                                       \
    do {                                                                   \
        VerifyResult r = verifyProgram((prog).data(),                      \
                                       static_cast<unsigned>((prog).size())); \
        CHECK(r.status == (expected));                                     \
    } while (0)

SockFilter insn(uint16_t code, uint8_t jt, uint8_t jf, uint32_t k) {
    return SockFilter{code, jt, jf, k};
}
SockFilter ret(uint32_t value) {
    return insn(BPF_RET | BPF_K, 0, 0, value);
}

void group(const char* name) {
    g_group = name;
    std::printf("[group] %s\n", name);
}

// ---------------------------------------------------------------------------
// Malformed bytecode must be rejected by the static verifier.
// ---------------------------------------------------------------------------
void test_verifier_rejects_malformed() {
    group("verifier/malformed");

    {  // Empty / null programs.
        VerifyResult r = verifyProgram(nullptr, 0);
        CHECK(r.status == VerifyStatus::EmptyProgram);
        std::vector<SockFilter> empty;
        CHECK_VERIFY(empty, VerifyStatus::EmptyProgram);
    }

    {  // Unknown opcode.
        // 0x17 = MISC class with an unimplemented MISC operation.
        std::vector<SockFilter> p = {insn(0x17, 0, 0, 0),
                                     ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::InvalidOpcode);
    }

    {  // LD BPF_H|ABS (half-word) is not a legal seccomp load.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_H | BPF_ABS, 0, 0, 0),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::InvalidOpcode);
    }

    {  // LD BPF_B|ABS (byte) is not a legal seccomp load.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_B | BPF_ABS, 0, 0, 0),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::InvalidOpcode);
    }

    {  // seccomp_data load: offset not 4-byte aligned.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_ABS, 0, 0, 2),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::BadDataOffset);
    }

    {  // seccomp_data load: offset runs past the 64-byte structure.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_ABS, 0, 0, 64),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::BadDataOffset);
    }

    {  // seccomp_data load: last valid offset is 60.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_ABS, 0, 0, 60),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::Ok);
    }

    {  // Unconditional jump past the end.
        std::vector<SockFilter> p = {
            insn(BPF_JMP | BPF_JA, 0, 0, 10),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::JumpOutOfBounds);
    }

    {  // Backward unconditional jump (offset -1).
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 1),
            insn(BPF_JMP | BPF_JA, 0, 0, 0xffffffffu),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::BackwardJump);
    }

    {  // Conditional jump whose true target is out of bounds.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 1),
            insn(BPF_JMP | BPF_JEQ | BPF_K, 5, 0, 1),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::JumpOutOfBounds);
    }

    {  // Conditional offsets are 8-bit unsigned, so they can only go forward;
       // a forward conditional jump with both valid targets is accepted.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 1),
            insn(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, 1),
            ret(SECCOMP_RET_KILL_THREAD),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::Ok);
    }

    {  // Division by zero immediate.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 10),
            insn(BPF_ALU | BPF_DIV | BPF_K, 0, 0, 0),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::DivideByZero);
    }

    {  // Modulo by zero immediate.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 10),
            insn(BPF_ALU | BPF_MOD | BPF_K, 0, 0, 0),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::DivideByZero);
    }

    {  // Scratch slot index out of range on store.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 1),
            insn(BPF_ST | BPF_W | BPF_MEM, 0, 0, 16),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::BadMemoryOperand);
    }

    {  // Scratch slot index out of range on load.
        std::vector<SockFilter> p = {
            insn(BPF_LDX | BPF_W | BPF_IMM, 0, 0, 1),
            insn(BPF_STX | BPF_W | BPF_MEM, 0, 0, 0),
            insn(BPF_LD | BPF_W | BPF_MEM, 0, 0, 15),
            ret(SECCOMP_RET_ALLOW)};
        // Slot 15 was never written.
        CHECK_VERIFY(p, VerifyStatus::UninitializedMemoryRead);
    }

    {  // Reading an uninitialized scratch word straight away.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_MEM, 0, 0, 3),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::UninitializedMemoryRead);
    }

    {  // No RET at all.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 1)};
        CHECK_VERIFY(p, VerifyStatus::MissingReturn);
    }

    {  // RET exists but the entry path can fall off the end.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 1),
            insn(BPF_JMP | BPF_JA, 0, 0, 1),  // skips the RET
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::JumpOutOfBounds);
    }

    {  // Unreachable instruction after an unconditional return.
        std::vector<SockFilter> p = {
            ret(SECCOMP_RET_ALLOW),
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 1),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::UnreachableInstruction);
    }

    {  // Program longer than BPF_MAXINSNS.
        std::vector<SockFilter> p(BPF_MAXINSNS + 1,
                                  ret(SECCOMP_RET_ALLOW));
        CHECK_VERIFY(p, VerifyStatus::ProgramTooLong);
    }

    {  // Uninitialized read reachable only on one branch.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 1),
            insn(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, 1),
            insn(BPF_ST | BPF_W | BPF_MEM, 0, 0, 0),  // true: init M[0]
            insn(BPF_LD | BPF_W | BPF_MEM, 0, 0, 0),  // false: not inited
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::UninitializedMemoryRead);
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Well-formed programs verify successfully, including every instruction class.
// ---------------------------------------------------------------------------
void test_verifier_accepts_wellformed() {
    group("verifier/wellformed");

    {  // Minimal allow-all filter.
        std::vector<SockFilter> p = {ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::Ok);
    }

    {  // Exercise LD/LDX/ST/STX/MISC and the full ALU/JMP vocabulary.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 100),
            insn(BPF_LDX | BPF_W | BPF_IMM, 0, 0, 7),
            insn(BPF_STX | BPF_W | BPF_MEM, 0, 0, 1),
            insn(BPF_ST | BPF_W | BPF_MEM, 0, 0, 0),
            insn(BPF_MISC | BPF_TAX, 0, 0, 0),
            insn(BPF_MISC | BPF_TXA, 0, 0, 0),
            insn(BPF_ALU | BPF_ADD | BPF_X, 0, 0, 0),
            insn(BPF_ALU | BPF_SUB | BPF_K, 0, 0, 1),
            insn(BPF_ALU | BPF_MUL | BPF_K, 0, 0, 2),
            insn(BPF_ALU | BPF_DIV | BPF_K, 0, 0, 2),
            insn(BPF_ALU | BPF_MOD | BPF_K, 0, 0, 3),
            insn(BPF_ALU | BPF_OR | BPF_K, 0, 0, 0xff),
            insn(BPF_ALU | BPF_AND | BPF_K, 0, 0, 0xf),
            insn(BPF_ALU | BPF_XOR | BPF_K, 0, 0, 0x5),
            insn(BPF_ALU | BPF_LSH | BPF_K, 0, 0, 2),
            insn(BPF_ALU | BPF_RSH | BPF_K, 0, 0, 1),
            insn(BPF_ALU | BPF_NEG | BPF_K, 0, 0, 0),
            insn(BPF_LD | BPF_W | BPF_MEM, 0, 0, 0),
            insn(BPF_LDX | BPF_W | BPF_MEM, 0, 0, 1),
            insn(BPF_JMP | BPF_JGT | BPF_K, 1, 0, 0),
            insn(BPF_JMP | BPF_JGE | BPF_X, 1, 0, 0),
            insn(BPF_JMP | BPF_JSET | BPF_K, 1, 0, 1),
            ret(SECCOMP_RET_ALLOW),
            ret(SECCOMP_RET_ERRNO | 1)};
        CHECK_VERIFY(p, VerifyStatus::Ok);
    }

    {  // A scratch word written on both branches is safe to read at the join.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 1),
            insn(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, 1),
            insn(BPF_ST | BPF_W | BPF_MEM, 0, 0, 5),  // true
            insn(BPF_ST | BPF_W | BPF_MEM, 0, 0, 5),  // false
            insn(BPF_LD | BPF_W | BPF_MEM, 0, 0, 5),
            ret(SECCOMP_RET_ALLOW)};
        CHECK_VERIFY(p, VerifyStatus::Ok);
    }

    {  // Realistic seccomp: architecture check then syscall allow-list.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_ABS, 0, 0, 4),
            insn(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, AUDIT_ARCH_X86_64),
            ret(SECCOMP_RET_KILL_PROCESS),
            insn(BPF_LD | BPF_W | BPF_ABS, 0, 0, 0),
            insn(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 59),
            ret(SECCOMP_RET_ALLOW),
            ret(SECCOMP_RET_ERRNO | 1)};
        CHECK_VERIFY(p, VerifyStatus::Ok);
    }
}

// ---------------------------------------------------------------------------
// Evaluator semantics.
// ---------------------------------------------------------------------------
SeccompData makeData(int nr) {
    SeccompData data{};
    data.nr = nr;
    data.arch = AUDIT_ARCH_X86_64;
    data.instruction_pointer = 0xdeadbeef;
    data.args[0] = 0x1122334455667788ull;
    return data;
}

void test_evaluator() {
    group("evaluator");

    {  // Syscall match returns ALLOW, otherwise ERRNO.
        std::vector<SockFilter> p = {
            insn(BPF_LD | BPF_W | BPF_ABS, 0, 0, 0),
            insn(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 59),
            ret(SECCOMP_RET_ALLOW),
            ret(SECCOMP_RET_ERRNO | 1)};
        EvalResult ok = evaluateProgram(p.data(), p.size(), makeData(59));
        CHECK(ok.status == EvalStatus::Ok);
        CHECK(ok.value == SECCOMP_RET_ALLOW);
        EvalResult denied = evaluateProgram(p.data(), p.size(), makeData(60));
        CHECK(denied.value == (SECCOMP_RET_ERRNO | 1u));
    }

    {  // seccomp_data fields: arch and the low 32 bits of arg0.
        std::vector<SockFilter> archProg = {
            insn(BPF_LD | BPF_W | BPF_ABS, 0, 0, 4),
            insn(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, AUDIT_ARCH_X86_64),
            ret(SECCOMP_RET_ALLOW),
            ret(SECCOMP_RET_KILL_PROCESS)};
        CHECK(evaluateProgram(archProg.data(), archProg.size(), makeData(1))
                  .value == SECCOMP_RET_ALLOW);

        std::vector<SockFilter> argProg = {
            insn(BPF_LD | BPF_W | BPF_ABS, 0, 0, 16),  // low word of args[0]
            insn(BPF_RET | BPF_A_RET, 0, 0, 0)};
        CHECK(evaluateProgram(argProg.data(), argProg.size(), makeData(1))
                  .value == 0x55667788u);
    }

    {  // Runtime division by zero (X source) yields zero, never a crash.
        std::vector<SockFilter> divProg = {
            insn(BPF_LDX | BPF_W | BPF_IMM, 0, 0, 0),
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 42),
            insn(BPF_ALU | BPF_DIV | BPF_X, 0, 0, 0),
            insn(BPF_RET | BPF_A_RET, 0, 0, 0)};
        EvalResult r = evaluateProgram(divProg.data(), divProg.size(),
                                       makeData(1));
        CHECK(r.status == EvalStatus::Ok);
        CHECK(r.value == 0u);
    }

    {  // TAX/TXA move semantics through the X register.
        std::vector<SockFilter> moveProg = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 9),
            insn(BPF_MISC | BPF_TAX, 0, 0, 0),
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 0),
            insn(BPF_MISC | BPF_TXA, 0, 0, 0),
            insn(BPF_RET | BPF_A_RET, 0, 0, 0)};
        CHECK(evaluateProgram(moveProg.data(), moveProg.size(), makeData(1))
                  .value == 9u);
    }

    {  // Scratch store/load round trip.
        std::vector<SockFilter> memProg = {
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 1234),
            insn(BPF_ST | BPF_W | BPF_MEM, 0, 0, 7),
            insn(BPF_LD | BPF_W | BPF_IMM, 0, 0, 0),
            insn(BPF_LD | BPF_W | BPF_MEM, 0, 0, 7),
            insn(BPF_RET | BPF_A_RET, 0, 0, 0)};
        CHECK(evaluateProgram(memProg.data(), memProg.size(), makeData(1))
                  .value == 1234u);
    }

    {  // BPF_LEN returns the seccomp_data size (64 bytes).
        std::vector<SockFilter> lenProg = {
            insn(BPF_LD | BPF_W | BPF_LEN, 0, 0, 0),
            insn(BPF_RET | BPF_A_RET, 0, 0, 0)};
        CHECK(evaluateProgram(lenProg.data(), lenProg.size(), makeData(1))
                  .value == 64u);
        CHECK_VERIFY(lenProg, VerifyStatus::Ok);
    }

    {  // Invalid program is reported, not executed.
        std::vector<SockFilter> bad = {
            insn(BPF_ALU | BPF_DIV | BPF_K, 0, 0, 0),
            ret(SECCOMP_RET_ALLOW)};
        EvalResult r = evaluateProgram(bad.data(), bad.size(), makeData(1));
        CHECK(r.status == EvalStatus::InvalidProgram);
    }
}

// ---------------------------------------------------------------------------
// Kernel precedence merge and stacked filters.
// ---------------------------------------------------------------------------
void test_merge_precedence() {
    group("merge/precedence");

    // Strict kernel ordering, highest severity first.
    const uint32_t ordered[8] = {
        SECCOMP_RET_KILL_PROCESS, SECCOMP_RET_KILL_THREAD,
        SECCOMP_RET_TRAP,         SECCOMP_RET_ERRNO,
        SECCOMP_RET_USER_NOTIF,   SECCOMP_RET_TRACE,
        SECCOMP_RET_LOG,          SECCOMP_RET_ALLOW};

    for (int stronger = 0; stronger < 8; ++stronger) {
        for (int weaker = stronger + 1; weaker < 8; ++weaker) {
            uint32_t winner =
                mergeSeccompReturn(ordered[weaker], ordered[stronger]);
            CHECK((winner & SECCOMP_RET_ACTION_FULL) ==
                  (ordered[stronger] & SECCOMP_RET_ACTION_FULL));
            // Merge must be order-independent for the action verdict.
            uint32_t winner2 =
                mergeSeccompReturn(ordered[stronger], ordered[weaker]);
            CHECK((winner2 & SECCOMP_RET_ACTION_FULL) ==
                  (ordered[stronger] & SECCOMP_RET_ACTION_FULL));
        }
    }

    {  // Same severity keeps the smallest 16-bit return data.
        uint32_t e1 = SECCOMP_RET_ERRNO | 5u;
        uint32_t e2 = SECCOMP_RET_ERRNO | 2u;
        CHECK(mergeSeccompReturn(e1, e2) == e2);
        CHECK(mergeSeccompReturn(e2, e1) == e2);
        CHECK(mergeSeccompReturn(e2, e2) == e2);
    }

    {  // Equal full values are stable.
        uint32_t v = SECCOMP_RET_LOG;
        CHECK(mergeSeccompReturn(v, v) == v);
    }
}

void test_stack() {
    group("stack");

    // Filter A: deny syscall 1 with ERRNO(2).
    std::vector<SockFilter> filterA = {
        insn(BPF_LD | BPF_W | BPF_ABS, 0, 0, 0),
        insn(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 1),
        ret(SECCOMP_RET_ERRNO | 2u),
        ret(SECCOMP_RET_ALLOW)};

    // Filter B: trap everything.
    std::vector<SockFilter> filterB = {
        ret(SECCOMP_RET_TRAP)};

    // Filter C: kill the process for syscall 1, allow the rest.
    std::vector<SockFilter> filterC = {
        insn(BPF_LD | BPF_W | BPF_ABS, 0, 0, 0),
        insn(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 1),
        ret(SECCOMP_RET_KILL_PROCESS),
        ret(SECCOMP_RET_ALLOW)};

    const SockFilter* progs[3] = {filterA.data(), filterB.data(),
                                  filterC.data()};
    unsigned int lens[3] = {static_cast<unsigned>(filterA.size()),
                            static_cast<unsigned>(filterB.size()),
                            static_cast<unsigned>(filterC.size())};

    {  // KILL_PROCESS outranks TRAP and ERRNO regardless of stack order.
        EvalResult r = evaluateStack(progs, lens, 3, makeData(1));
        CHECK(r.status == EvalStatus::Ok);
        CHECK(r.value == SECCOMP_RET_KILL_PROCESS);
    }

    {  // For other syscalls TRAP outranks ALLOW/ERRNO-allow paths.
        EvalResult r = evaluateStack(progs, lens, 3, makeData(99));
        CHECK(r.value == SECCOMP_RET_TRAP);
    }

    {  // An empty stack defaults to ALLOW.
        EvalResult r = evaluateStack(nullptr, nullptr, 0, makeData(1));
        CHECK(r.status == EvalStatus::Ok);
        CHECK(r.value == SECCOMP_RET_ALLOW);
    }

    {  // A malformed filter in the stack is reported with its index.
        std::vector<SockFilter> bad = {
            insn(BPF_JMP | BPF_JA, 0, 0, 100)};
        const SockFilter* mixed[2] = {filterA.data(), bad.data()};
        unsigned int mixedLens[2] = {
            static_cast<unsigned>(filterA.size()),
            static_cast<unsigned>(bad.size())};
        EvalResult r = evaluateStack(mixed, mixedLens, 2, makeData(1));
        CHECK(r.status == EvalStatus::InvalidProgram);
        CHECK(r.filter_index == 1);
    }
}

int main() {
    test_verifier_rejects_malformed();
    test_verifier_accepts_wellformed();
    test_evaluator();
    test_merge_precedence();
    test_stack();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
