#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace gvnpre {

constexpr uint32_t kInvalidId = UINT32_MAX;

enum class Op : uint8_t {
    Const = 0,
    Add,
    Sub,
    Mul,
    And,
    Or,
    Ne,
    Div
};

enum class TermKind : uint8_t {
    Return = 0,
    Branch,
    CondBranch
};

struct Instruction {
    uint32_t result = kInvalidId;
    Op op = Op::Const;
    std::vector<uint32_t> operands;
    int64_t immediate = 0;
    bool dead = false;
};

struct PhiIncoming {
    uint32_t value = kInvalidId;
    uint32_t predecessor = kInvalidId;
};

struct Phi {
    uint32_t result = kInvalidId;
    std::vector<PhiIncoming> incoming;
    bool dead = false;
};

struct Terminator {
    TermKind kind = TermKind::Return;
    uint32_t value = kInvalidId;
    uint32_t target = kInvalidId;
    uint32_t thenBlock = kInvalidId;
    uint32_t elseBlock = kInvalidId;
};

struct Block {
    uint32_t id = 0;
    std::string name;
    std::vector<Phi> phis;
    std::vector<Instruction> instructions;
    Terminator terminator;
    std::vector<uint32_t> predecessors;
};

struct Parameter {
    uint32_t id = kInvalidId;
    std::string name;
};

struct ExprKey {
    Op op = Op::Add;
    std::vector<uint32_t> operands;
    int64_t immediate = 0;

    bool operator==(const ExprKey& other) const noexcept {
        return op == other.op && immediate == other.immediate &&
               operands == other.operands;
    }
};

struct ExprKeyHash {
    size_t operator()(const ExprKey& key) const noexcept {
        uint64_t hash = 0x9e3779b97f4a7c15ULL ^
                        static_cast<uint64_t>(static_cast<unsigned>(key.op));
        hash ^= static_cast<uint64_t>(key.immediate) * 0xbf58476d1ce4e5b9ULL;
        for (uint32_t operand : key.operands) {
            uint64_t x = static_cast<uint64_t>(operand) +
                         0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
            x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
            x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
            x ^= x >> 31;
            hash ^= x + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
        }
        return static_cast<size_t>(hash);
    }
};

class Function {
public:
    std::string name;
    std::vector<Block> blocks;
    std::vector<Parameter> parameters;
    uint32_t nextValue = 0;
    std::unordered_map<uint32_t, int64_t> constantValues;

    uint32_t newBlock(std::string name = "") {
        const uint32_t id = static_cast<uint32_t>(blocks.size());
        Block block;
        block.id = id;
        block.name = std::move(name);
        blocks.push_back(std::move(block));
        return id;
    }

    uint32_t newValue() noexcept {
        return nextValue++;
    }

    uint32_t addParameter(std::string name) {
        const uint32_t id = newValue();
        parameters.push_back(Parameter{id, std::move(name)});
        return id;
    }

    Block& block(uint32_t id) {
        return blocks.at(static_cast<size_t>(id));
    }

    const Block& block(uint32_t id) const {
        return blocks.at(static_cast<size_t>(id));
    }

    uint32_t entryBlock() const {
        return blocks.empty() ? kInvalidId : blocks.front().id;
    }

    uint32_t addConst(uint32_t blockId, int64_t value) {
        const uint32_t result = newValue();
        Instruction instruction;
        instruction.result = result;
        instruction.op = Op::Const;
        instruction.immediate = value;
        block(blockId).instructions.push_back(std::move(instruction));
        constantValues.emplace(result, value);
        return result;
    }

    uint32_t addBinary(uint32_t blockId, Op op, uint32_t lhs, uint32_t rhs) {
        const uint32_t result = newValue();
        Instruction instruction;
        instruction.result = result;
        instruction.op = op;
        instruction.operands = {lhs, rhs};
        block(blockId).instructions.push_back(std::move(instruction));
        return result;
    }

    uint32_t addPhi(uint32_t blockId, std::vector<PhiIncoming> incoming) {
        const uint32_t result = newValue();
        Phi phi;
        phi.result = result;
        phi.incoming = std::move(incoming);
        block(blockId).phis.push_back(std::move(phi));
        return result;
    }

    void setReturn(uint32_t blockId, uint32_t value) {
        Terminator terminator;
        terminator.kind = TermKind::Return;
        terminator.value = value;
        block(blockId).terminator = std::move(terminator);
    }

    void setBranch(uint32_t blockId, uint32_t target) {
        Terminator terminator;
        terminator.kind = TermKind::Branch;
        terminator.target = target;
        block(blockId).terminator = std::move(terminator);
    }

    void setConditionalBranch(uint32_t blockId, uint32_t condition,
                              uint32_t thenBlock, uint32_t elseBlock) {
        Terminator terminator;
        terminator.kind = TermKind::CondBranch;
        terminator.value = condition;
        terminator.thenBlock = thenBlock;
        terminator.elseBlock = elseBlock;
        block(blockId).terminator = std::move(terminator);
    }

    std::vector<uint32_t> successors(uint32_t blockId) const {
        const Terminator& terminator = block(blockId).terminator;
        switch (terminator.kind) {
            case TermKind::Return:
                return {};
            case TermKind::Branch:
                return {terminator.target};
            case TermKind::CondBranch: {
                std::vector<uint32_t> result;
                if (terminator.thenBlock != kInvalidId) {
                    result.push_back(terminator.thenBlock);
                }
                if (terminator.elseBlock != kInvalidId &&
                    terminator.elseBlock != terminator.thenBlock) {
                    result.push_back(terminator.elseBlock);
                }
                return result;
            }
        }
        return {};
    }

    void computeCfg() {
        for (Block& block : blocks) {
            block.predecessors.clear();
        }
        for (const Block& block : blocks) {
            for (uint32_t successor : successors(block.id)) {
                if (successor < blocks.size()) {
                    blocks[static_cast<size_t>(successor)]
                        .predecessors.push_back(block.id);
                }
            }
        }
    }
};

inline bool isCommutative(Op op) noexcept {
    return op == Op::Add || op == Op::Mul || op == Op::And || op == Op::Or;
}

inline bool isExpressionOp(Op op) noexcept {
    return op == Op::Add || op == Op::Sub || op == Op::Mul ||
           op == Op::And || op == Op::Or || op == Op::Ne || op == Op::Div;
}

inline bool isTrappingOp(Op op) noexcept {
    return op == Op::Div;
}

inline const char* opName(Op op) noexcept {
    switch (op) {
        case Op::Const: return "const";
        case Op::Add: return "add";
        case Op::Sub: return "sub";
        case Op::Mul: return "mul";
        case Op::And: return "and";
        case Op::Or: return "or";
        case Op::Ne: return "ne";
        case Op::Div: return "div";
    }
    return "unknown";
}

inline ExprKey canonicalizeKey(ExprKey key) {
    if (isCommutative(key.op)) {
        std::sort(key.operands.begin(), key.operands.end());
    }
    return key;
}

inline ExprKey makeKey(Op op, std::vector<uint32_t> operands) {
    return canonicalizeKey(ExprKey{op, std::move(operands), 0});
}

inline ExprKey makeConstantKey(int64_t value) {
    return ExprKey{Op::Const, {}, value};
}

inline bool foldBinary(Op op, int64_t lhs, int64_t rhs, int64_t& result) {
    switch (op) {
        case Op::Add:
            result = lhs + rhs;
            return true;
        case Op::Sub:
            result = lhs - rhs;
            return true;
        case Op::Mul:
            result = lhs * rhs;
            return true;
        case Op::And:
            result = lhs & rhs;
            return true;
        case Op::Or:
            result = lhs | rhs;
            return true;
        case Op::Ne:
            result = (lhs != rhs) ? 1 : 0;
            return true;
        case Op::Div:
            if (rhs == 0) {
                return false;
            }
            result = lhs / rhs;
            return true;
        case Op::Const:
            return false;
    }
    return false;
}

} // namespace gvnpre
