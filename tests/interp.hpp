#pragma once

// Reference interpreter for the SCCP test suite.  It reuses the library's
// pure two's-complement evaluators so that optimized and unoptimized IR are
// compared under identical arithmetic semantics.

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <vector>

#include <sccp/sccp.hpp>

namespace sccp_test {

struct InterpResult {
    bool trapped = false;  // Divide-by-zero on a reachable instruction.
    std::uint64_t value = 0;
};

inline InterpResult interpret(const sccp::CFG &cfg,
                              const std::vector<std::uint64_t> &args,
                              std::size_t maxSteps = 10'000'000) {
    std::vector<std::uint64_t> values(cfg.values().size(), 0);

    // Constants may live outside any block (a global constant pool); seed
    // their runtime values up front just like the SCCP engine does.
    for (const sccp::Value &value : cfg.values()) {
        if (value.op == sccp::Op::Const) {
            values[value.id] = sccp::truncate(value.imm, value.ty);
        }
    }

    for (std::size_t i = 0; i < cfg.params().size(); ++i) {
        values[cfg.params()[i]] =
            i < args.size() ? args[i] : std::uint64_t{0};
    }

    sccp::Id blockId = 0;
    sccp::Id predecessor = sccp::NONE;
    std::size_t steps = 0;

    while (true) {
        if (++steps > maxSteps) {
            throw std::runtime_error(
                "interpreter: step budget exhausted (non-terminating CFG?)");
        }
        const sccp::Block &block = cfg.block(blockId);
        if (!block.alive) {
            throw std::runtime_error(
                "interpreter: reached a block marked unreachable");
        }

        for (sccp::Id instId : block.insts) {
            const sccp::Value &inst = cfg.value(instId);
            switch (inst.op) {
                case sccp::Op::Const:
                    values[instId] = sccp::truncate(inst.imm, inst.ty);
                    break;
                case sccp::Op::Param:
                    break;  // Already populated above.
                case sccp::Op::Copy:
                    values[instId] = sccp::truncate(values[inst.a], inst.ty);
                    break;
                case sccp::Op::Phi: {
                    std::uint64_t chosen = 0;
                    bool matched = false;
                    for (std::size_t i = 0; i < inst.phiBlocks.size(); ++i) {
                        if (inst.phiBlocks[i] == predecessor) {
                            chosen = values[inst.phiInputs[i]];
                            matched = true;
                            break;
                        }
                    }
                    if (!matched) {
                        throw std::runtime_error(
                            "interpreter: phi has no input for predecessor");
                    }
                    values[instId] = sccp::truncate(chosen, inst.ty);
                    break;
                }
                case sccp::Op::Trunc:
                case sccp::Op::SExt:
                case sccp::Op::ZExt:
                    values[instId] = sccp::computeConv(
                        inst.op, cfg.value(inst.a).ty, inst.ty,
                        values[inst.a]);
                    break;
                default: {
                    const bool shiftOp = inst.op == sccp::Op::Shl ||
                                         inst.op == sccp::Op::LShr ||
                                         inst.op == sccp::Op::AShr;
                    const sccp::Ty operandTy =
                        shiftOp ? inst.ty : cfg.value(inst.a).ty;
                    const auto folded = sccp::computeBinary(
                        inst.op, inst.ty, operandTy,
                        values[inst.a], values[inst.b]);
                    if (!folded.has_value()) {
                        return InterpResult{true, 0};
                    }
                    values[instId] = *folded;
                    break;
                }
            }
        }

        const sccp::Terminator &term = block.term;
        if (term.kind == sccp::TermKind::Ret) {
            const std::uint64_t ret =
                term.retVal == sccp::NONE ? 0U : values[term.retVal];
            return InterpResult{false, ret};
        }
        if (term.cond == sccp::NONE) {
            predecessor = blockId;
            blockId = term.trueDest;
        } else {
            predecessor = blockId;
            blockId = values[term.cond] != 0U ? term.trueDest
                                              : term.falseDest;
        }
    }
}

}  // namespace sccp_test
