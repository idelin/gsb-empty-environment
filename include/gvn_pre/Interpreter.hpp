#pragma once

#include "gvn_pre/IR.hpp"

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace gvnpre {

class Interpreter {
public:
    struct Result {
        bool returned = false;
        bool trapped = false;
        std::string trapReason;
        int64_t returnValue = 0;
        uint64_t ordinaryInstructions = 0;
        uint64_t phiSelections = 0;
        uint64_t terminators = 0;
        uint64_t steps = 0;
        std::map<std::string, uint64_t> opcodeCounts;

        uint64_t computationalInstructions() const {
            return ordinaryInstructions;
        }

        uint64_t allIRInstructions() const {
            return ordinaryInstructions + phiSelections + terminators;
        }

        uint64_t countOp(const char* name) const {
            auto found = opcodeCounts.find(name);
            return found == opcodeCounts.end() ? 0 : found->second;
        }
    };

    explicit Interpreter(const Function& function) : function_(function) {}

    Result run(const std::vector<int64_t>& arguments,
               uint64_t maxSteps = 50'000'000ULL) const {
        if (arguments.size() != function_.parameters.size()) {
            throw std::invalid_argument("argument count does not match parameters");
        }

        Result result;
        std::vector<int64_t> values(static_cast<size_t>(function_.nextValue), 0);
        for (size_t index = 0; index < function_.parameters.size(); ++index) {
            values[static_cast<size_t>(function_.parameters[index].id)] =
                arguments[index];
        }

        uint32_t current = function_.entryBlock();
        uint32_t previous = kInvalidId;

        while (current != kInvalidId && current < function_.blocks.size()) {
            const Block& block = function_.block(current);

            for (const Phi& phi : block.phis) {
                if (result.steps++ >= maxSteps) {
                    result.trapped = true;
                    result.trapReason = "step limit exceeded";
                    return result;
                }
                ++result.phiSelections;
                ++result.opcodeCounts["phi"];

                uint32_t incomingValue = kInvalidId;
                for (const PhiIncoming& incoming : phi.incoming) {
                    if (incoming.predecessor == previous) {
                        incomingValue = incoming.value;
                        break;
                    }
                }
                if (incomingValue == kInvalidId ||
                    incomingValue >= function_.nextValue) {
                    result.trapped = true;
                    result.trapReason = "phi has no incoming value for predecessor";
                    return result;
                }
                values[static_cast<size_t>(phi.result)] =
                    values[static_cast<size_t>(incomingValue)];
            }

            for (const Instruction& instruction : block.instructions) {
                if (result.steps++ >= maxSteps) {
                    result.trapped = true;
                    result.trapReason = "step limit exceeded";
                    return result;
                }
                ++result.ordinaryInstructions;
                ++result.opcodeCounts[opName(instruction.op)];

                if (instruction.result >= function_.nextValue) {
                    result.trapped = true;
                    result.trapReason = "invalid instruction result";
                    return result;
                }

                switch (instruction.op) {
                    case Op::Const:
                        values[static_cast<size_t>(instruction.result)] =
                            instruction.immediate;
                        break;
                    case Op::Add:
                    case Op::Sub:
                    case Op::Mul:
                    case Op::And:
                    case Op::Or:
                    case Op::Ne:
                    case Op::Div: {
                        if (instruction.operands.size() != 2) {
                            result.trapped = true;
                            result.trapReason = "binary instruction has wrong operand count";
                            return result;
                        }
                        const uint32_t lhsId = instruction.operands[0];
                        const uint32_t rhsId = instruction.operands[1];
                        if (lhsId >= function_.nextValue || rhsId >= function_.nextValue) {
                            result.trapped = true;
                            result.trapReason = "invalid binary operand";
                            return result;
                        }
                        const int64_t lhs = values[static_cast<size_t>(lhsId)];
                        const int64_t rhs = values[static_cast<size_t>(rhsId)];
                        int64_t folded = 0;
                        if (!foldBinary(instruction.op, lhs, rhs, folded)) {
                            result.trapped = true;
                            result.trapReason = "division by zero";
                            return result;
                        }
                        values[static_cast<size_t>(instruction.result)] = folded;
                        break;
                    }
                }
            }

            if (result.steps++ >= maxSteps) {
                result.trapped = true;
                result.trapReason = "step limit exceeded";
                return result;
            }
            ++result.terminators;
            const Terminator& terminator = block.terminator;

            switch (terminator.kind) {
                case TermKind::Return: {
                    if (terminator.value >= function_.nextValue) {
                        result.trapped = true;
                        result.trapReason = "invalid return value";
                        return result;
                    }
                    result.returned = true;
                    result.returnValue =
                        values[static_cast<size_t>(terminator.value)];
                    return result;
                }
                case TermKind::Branch:
                    previous = current;
                    current = terminator.target;
                    break;
                case TermKind::CondBranch: {
                    if (terminator.value >= function_.nextValue) {
                        result.trapped = true;
                        result.trapReason = "invalid branch condition";
                        return result;
                    }
                    const int64_t condition =
                        values[static_cast<size_t>(terminator.value)];
                    previous = current;
                    current = (condition != 0) ? terminator.thenBlock
                                                : terminator.elseBlock;
                    break;
                }
            }
        }

        result.trapped = true;
        result.trapReason = "control flow left the function";
        return result;
    }

    Result run(const std::unordered_map<std::string, int64_t>& arguments) const {
        std::vector<int64_t> positional;
        positional.reserve(function_.parameters.size());
        for (const Parameter& parameter : function_.parameters) {
            auto found = arguments.find(parameter.name);
            if (found == arguments.end()) {
                throw std::invalid_argument("missing parameter: " + parameter.name);
            }
            positional.push_back(found->second);
        }
        return run(positional);
    }

private:
    const Function& function_;
};

} // namespace gvnpre
