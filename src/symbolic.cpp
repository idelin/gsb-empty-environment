#include "bpf_internal.hpp"

namespace seccomp_verifier::internal {

namespace {

struct SymState {
    std::uint32_t a = 0; // ExprArena id for A
    std::uint32_t x = 0; // ExprArena id for X
    std::array<std::uint32_t, kScratchWords> memory{}; // M[k] expr ids
};

class Explorer {
public:
    Explorer(const std::vector<SockFilter> &program,
             const VerifyOptions &options)
        : program_(program), options_(options) {
        zeroExpr_ = arena_.constant(0);
        state_.a = zeroExpr_;
        state_.x = zeroExpr_;
        for (std::size_t k = 0; k < kScratchWords; ++k) {
            state_.memory[k] = zeroExpr_;
        }
    }

    SymbolicResult run() {
        dfs(0, state_);
        SymbolicResult result;
        result.arena = std::move(arena_);
        result.leaves = std::move(leaves_);
        result.complete = complete_;
        result.exploredStates = states_;
        result.incompleteReason = incompleteReason_;
        return result;
    }

private:
    const std::vector<SockFilter> &program_;
    const VerifyOptions &options_;

    ExprArena arena_;
    std::uint32_t zeroExpr_ = 0;
    SymState state_;

    std::vector<Constraint> constraints_;
    std::vector<std::size_t> path_;
    std::vector<AllowLeaf> leaves_;
    std::size_t states_ = 0;
    bool complete_ = true;
    std::string incompleteReason_;

    void markIncomplete(const std::string &reason) {
        if (complete_) {
            complete_ = false;
            incompleteReason_ = reason;
        }
    }

    void recordAllowLeaf(const std::vector<Constraint> &extra) {
        if (leaves_.size() >= options_.maxAllowLeaves) {
            markIncomplete("symbolic ALLOW leaf cap (" +
                           std::to_string(options_.maxAllowLeaves) +
                           ") reached");
            return;
        }
        AllowLeaf leaf;
        leaf.constraints.reserve(constraints_.size() + extra.size());
        leaf.constraints = constraints_;
        leaf.constraints.insert(leaf.constraints.end(), extra.begin(),
                                extra.end());
        leaf.path = path_;
        leaves_.push_back(std::move(leaf));
    }

    void dfs(std::size_t pc, SymState state) {
        if (!complete_) {
            return;
        }
        if (++states_ > options_.maxSymbolicStates) {
            markIncomplete("symbolic state budget (" +
                          std::to_string(options_.maxSymbolicStates) +
                          ") exceeded");
            return;
        }
        if (pc >= program_.size()) {
            return;
        }

        path_.push_back(pc);
        const SockFilter &ins = program_[pc];
        const std::uint16_t code = ins.code;
        const std::uint16_t cls = bpfClass(code);

        if (cls == kBPF_RET) {
            if (bpfRval(code) == kBPF_RVAL_A) {
                // Return value is A: the filter ALLOWs iff the action nibble
                // equals SECCOMP_RET_ALLOW.
                const std::uint32_t actionExpr =
                    arena_.binary(kBPF_AND, state.a,
                                  arena_.constant(kSeccompRetActionMask));
                const std::vector<Constraint> extra = {
                    {actionExpr, RelOp::Eq,
                     arena_.constant(kSeccompRetAllow)}};
                recordAllowLeaf(extra);
            } else if ((ins.k & kSeccompRetActionMask) == kSeccompRetAllow) {
                recordAllowLeaf({});
            }
            path_.pop_back();
            return;
        }

        if (cls == kBPF_JMP) {
            exploreJump(pc, ins, state);
            path_.pop_back();
            return;
        }

        stepInstruction(ins, state);
        const std::size_t next = pc + 1;
        if (next < program_.size()) {
            dfs(next, state);
        }
        path_.pop_back();
    }

    void exploreJump(std::size_t pc, const SockFilter &ins,
                     const SymState &state) {
        const std::uint16_t code = ins.code;
        const std::uint16_t op = bpfOp(code);

        if (op == kBPF_JA) {
            const std::uint64_t target =
                static_cast<std::uint64_t>(pc) + 1u +
                static_cast<std::uint64_t>(ins.k);
            if (target < program_.size()) {
                dfs(static_cast<std::size_t>(target), state);
            }
            return;
        }

        const std::uint32_t operand =
            bpfSrc(code) == kBPF_X ? state.x : arena_.constant(ins.k);
        const std::uint32_t aExpr = state.a;

        Constraint taken;
        Constraint notTaken;
        switch (op) {
        case kBPF_JEQ:
            taken = {aExpr, RelOp::Eq, operand};
            notTaken = {aExpr, RelOp::Ne, operand};
            break;
        case kBPF_JGT:
            taken = {aExpr, RelOp::Ugt, operand};
            notTaken = {aExpr, RelOp::Ule, operand};
            break;
        case kBPF_JGE:
            taken = {aExpr, RelOp::Uge, operand};
            notTaken = {aExpr, RelOp::Ult, operand};
            break;
        case kBPF_JSET: {
            const std::uint32_t masked =
                arena_.binary(kBPF_AND, aExpr, operand);
            const std::uint32_t zero = arena_.constant(0);
            taken = {masked, RelOp::Ne, zero};
            notTaken = {masked, RelOp::Eq, zero};
            break;
        }
        default:
            return;
        }

        const std::size_t trueTarget =
            pc + 1u + static_cast<std::size_t>(ins.jt);
        const std::size_t falseTarget =
            pc + 1u + static_cast<std::size_t>(ins.jf);

        if (trueTarget < program_.size()) {
            constraints_.push_back(taken);
            if (quickFeasible(arena_, constraints_)) {
                dfs(trueTarget, state);
            }
            constraints_.pop_back();
        }
        if (falseTarget < program_.size()) {
            constraints_.push_back(notTaken);
            if (quickFeasible(arena_, constraints_)) {
                dfs(falseTarget, state);
            }
            constraints_.pop_back();
        }
    }

    void stepInstruction(const SockFilter &ins, SymState &state) {
        const std::uint16_t code = ins.code;
        const std::uint16_t cls = bpfClass(code);

        switch (cls) {
        case kBPF_LD: {
            const std::uint16_t mode = bpfMode(code);
            if (mode == kBPF_IMM) {
                state.a = arena_.constant(ins.k);
            } else if (mode == kBPF_ABS) {
                state.a = arena_.absLoadExpr(ins.k, bpfSize(code));
            } else if (mode == kBPF_MEM) {
                if (ins.k < kScratchWords) {
                    state.a = state.memory[ins.k];
                }
            } else if (mode == kBPF_LEN) {
                state.a = arena_.constant(kSeccompDataSize);
            } else if (mode == kBPF_MSH) {
                const std::uint32_t byte =
                    arena_.absLoadExpr(ins.k, kBPF_B);
                const std::uint32_t lowNibble =
                    arena_.binary(kBPF_AND, byte, arena_.constant(0x0Fu));
                state.a = arena_.binary(kBPF_LSH, lowNibble,
                                         arena_.constant(2u));
            } else {
                // BPF_IND uses a runtime-computed byte offset; outside the
                // precise fixed-offset seccomp_data domain.
                markIncomplete("BPF_LD|BPF_IND at instruction " +
                                std::to_string(
                                    static_cast<std::size_t>(&ins -
                                                             program_.data())) +
                                " uses a dynamic offset that the symbolic "
                                "model does not cover");
            }
            break;
        }
        case kBPF_LDX: {
            const std::uint16_t mode = bpfMode(code);
            if (mode == kBPF_IMM) {
                state.x = arena_.constant(ins.k);
            } else if (mode == kBPF_MEM) {
                if (ins.k < kScratchWords) {
                    state.x = state.memory[ins.k];
                }
            } else if (bpfSize(code) == kBPF_B && mode == kBPF_MSH) {
                const std::uint32_t byte =
                    arena_.absLoadExpr(ins.k, kBPF_B);
                const std::uint32_t lowNibble =
                    arena_.binary(kBPF_AND, byte, arena_.constant(0x0Fu));
                state.x = arena_.binary(kBPF_LSH, lowNibble,
                                         arena_.constant(2u));
            } else {
                markIncomplete("unsupported BPF_LDX encoding at instruction");
            }
            break;
        }
        case kBPF_ST:
            if (ins.k < kScratchWords) {
                state.memory[ins.k] = state.a;
            }
            break;
        case kBPF_STX:
            if (ins.k < kScratchWords) {
                state.memory[ins.k] = state.x;
            }
            break;
        case kBPF_ALU: {
            const std::uint32_t source =
                bpfSrc(code) == kBPF_X ? state.x : arena_.constant(ins.k);
            state.a = arena_.binary(bpfOp(code), state.a, source);
            break;
        }
        case kBPF_MISC:
            if (code == static_cast<std::uint16_t>(kBPF_MISC | kBPF_TAX)) {
                state.x = state.a;
            } else if (code ==
                       static_cast<std::uint16_t>(kBPF_MISC | kBPF_TXA)) {
                state.a = state.x;
            }
            break;
        default:
            break;
        }
    }
};

} // namespace

SymbolicResult analyzeSymbolic(const std::vector<SockFilter> &program,
                               const VerifyOptions &options) {
    Explorer explorer(program, options);
    return explorer.run();
}

} // namespace seccomp_verifier::internal
