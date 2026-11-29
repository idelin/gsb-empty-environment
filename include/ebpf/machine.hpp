#ifndef EBPF_MACHINE_HPP
#define EBPF_MACHINE_HPP

#include "branch.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace ebpf {

constexpr std::size_t kEbpfRegCount = 11;

using RegFile = std::array<RegState, kEbpfRegCount>;

class ScalarMachine {
public:
    RegFile regs{};

    ScalarMachine() = default;

    bool alu(std::size_t dst, AluOp op, const RegState& src,
             bool is32 = false)
    {
        if (dst >= regs.size())
            return false;
        regs[dst] = apply_alu(regs[dst], src, op, is32);
        return regs[dst].valid;
    }

    bool alu_imm(std::size_t dst, AluOp op, std::uint64_t imm,
                 bool is32 = false)
    {
        return alu(dst, op, RegState::constant(imm), is32);
    }

    BranchPaths branch(std::size_t dst, const RegState& src,
                       CompareOp op, bool is32 = false) const
    {
        if (dst >= regs.size())
            return BranchPaths{};
        return branch_narrow(regs[dst], src, op, is32, false);
    }

    BranchPaths branch_imm(std::size_t dst, std::uint64_t imm,
                           CompareOp op, bool is32 = false) const
    {
        return branch(dst, RegState::constant(imm), op, is32);
    }

    BranchPaths branch_reg(std::size_t dst, std::size_t src,
                           CompareOp op, bool is32 = false) const
    {
        if (dst >= regs.size() || src >= regs.size())
            return BranchPaths{};
        return branch_narrow(regs[dst], regs[src], op, is32,
                             dst == src);
    }
};

enum class MiniKind : std::uint8_t {
    Alu,
    Jmp,
    Exit,
};

struct MiniInsn {
    MiniKind kind{MiniKind::Exit};
    AluOp alu{AluOp::Mov};
    CompareOp cmp{CompareOp::JEQ};
    bool is32{false};
    bool src_is_imm{false};
    std::uint8_t dst_reg{0};
    std::uint8_t src_reg{0};
    std::uint64_t imm{0};
    std::int32_t off{0};
};

inline MiniInsn mini_alu(std::uint8_t dst, AluOp op,
                         std::uint8_t src, bool is32 = false)
{
    MiniInsn insn;
    insn.kind = MiniKind::Alu;
    insn.alu = op;
    insn.dst_reg = dst;
    insn.src_reg = src;
    insn.is32 = is32;
    return insn;
}

inline MiniInsn mini_alu_imm(std::uint8_t dst, AluOp op,
                             std::uint64_t imm, bool is32 = false)
{
    MiniInsn insn = mini_alu(dst, op, 0, is32);
    insn.src_is_imm = true;
    insn.imm = imm;
    return insn;
}

inline MiniInsn mini_jmp(std::uint8_t dst, CompareOp op,
                         std::uint8_t src, std::int32_t off,
                         bool is32 = false)
{
    MiniInsn insn;
    insn.kind = MiniKind::Jmp;
    insn.cmp = op;
    insn.dst_reg = dst;
    insn.src_reg = src;
    insn.off = off;
    insn.is32 = is32;
    return insn;
}

inline MiniInsn mini_jmp_imm(std::uint8_t dst, CompareOp op,
                             std::uint64_t imm, std::int32_t off,
                             bool is32 = false)
{
    MiniInsn insn = mini_jmp(dst, op, 0, off, is32);
    insn.src_is_imm = true;
    insn.imm = imm;
    return insn;
}

inline MiniInsn mini_exit()
{
    return MiniInsn{};
}

struct AnalysisResult {
    bool exceeded_limit{false};
    std::size_t steps{0};
    std::size_t dead_true_edges{0};
    std::size_t dead_false_edges{0};
    std::size_t reachable_exits{0};
    std::size_t invalid_paths{0};
    std::vector<RegFile> exit_states;
};

inline AnalysisResult analyze_program(const std::vector<MiniInsn>& program,
                                      std::size_t step_limit = 200000)
{
    AnalysisResult result;
    if (program.empty())
        return result;

    std::vector<RegFile> incoming(program.size());
    std::vector<bool> reachable(program.size(), false);
    std::vector<bool> dead_true(program.size(), false);
    std::vector<bool> dead_false(program.size(), false);
    std::deque<std::size_t> work;

    reachable[0] = true;
    work.push_back(0);

    const auto enqueue = [&](std::size_t target, const RegFile& file) {
        if (target >= program.size()) {
            result.exit_states.push_back(file);
            ++result.reachable_exits;
            return;
        }
        if (!reachable[target]) {
            incoming[target] = file;
            reachable[target] = true;
            work.push_back(target);
            return;
        }
        for (std::size_t i = 0; i < kEbpfRegCount; ++i)
            incoming[target][i] =
                join_states(incoming[target][i], file[i]);
        work.push_back(target);
    };

    while (!work.empty()) {
        if (result.steps >= step_limit) {
            result.exceeded_limit = true;
            break;
        }
        ++result.steps;

        const std::size_t pc = work.front();
        work.pop_front();
        const RegFile file = incoming[pc];
        const MiniInsn& insn = program[pc];

        if (insn.kind == MiniKind::Exit) {
            result.exit_states.push_back(file);
            ++result.reachable_exits;
            continue;
        }

        if (insn.kind == MiniKind::Alu) {
            if (insn.dst_reg >= kEbpfRegCount ||
                (!insn.src_is_imm && insn.src_reg >= kEbpfRegCount))
                continue;
            RegFile next = file;
            const RegState src =
                insn.src_is_imm
                    ? RegState::constant(insn.imm)
                    : file[insn.src_reg];
            next[insn.dst_reg] =
                apply_alu(next[insn.dst_reg], src, insn.alu,
                          insn.is32);
            if (!next[insn.dst_reg].valid) {
                ++result.invalid_paths;
                continue;
            }
            enqueue(pc + 1, next);
            continue;
        }

        if (insn.dst_reg >= kEbpfRegCount ||
            (!insn.src_is_imm && insn.src_reg >= kEbpfRegCount))
            continue;
        const RegState src =
            insn.src_is_imm
                ? RegState::constant(insn.imm)
                : file[insn.src_reg];
        const BranchPaths paths = branch_narrow(
            file[insn.dst_reg], src, insn.cmp, insn.is32,
            !insn.src_is_imm && insn.dst_reg == insn.src_reg);

        if (!paths.true_possible) {
            if (!dead_true[pc]) {
                dead_true[pc] = true;
                ++result.dead_true_edges;
            }
        } else {
            RegFile next = file;
            next[insn.dst_reg] = paths.dst_true;
            if (!insn.src_is_imm)
                next[insn.src_reg] = paths.src_true;
            const std::int64_t target =
                static_cast<std::int64_t>(pc) + 1 + insn.off;
            if (target >= 0)
                enqueue(static_cast<std::size_t>(target), next);
        }

        if (!paths.false_possible) {
            if (!dead_false[pc]) {
                dead_false[pc] = true;
                ++result.dead_false_edges;
            }
        } else {
            RegFile next = file;
            next[insn.dst_reg] = paths.dst_false;
            if (!insn.src_is_imm)
                next[insn.src_reg] = paths.src_false;
            enqueue(pc + 1, next);
        }
    }

    return result;
}

} // namespace ebpf

#endif
