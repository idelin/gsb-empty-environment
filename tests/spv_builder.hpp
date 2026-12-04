// Minimal, dependency-free SPIR-V word-stream builder for unit tests and the
// fixture generator. It knows nothing about validation: tests deliberately
// use it to emit both spec-conformant and malformed bytecode.
#pragma once

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace spvtest {

constexpr std::uint32_t kMagic = 0x07230203u;

// Opcode numbers used by the scenarios (see SPIR-V specification table).
constexpr std::uint16_t kOpCapability = 17;
constexpr std::uint16_t kOpMemoryModel = 14;
constexpr std::uint16_t kOpEntryPoint = 15;
constexpr std::uint16_t kOpExecutionMode = 16;
constexpr std::uint16_t kOpTypeVoid = 19;
constexpr std::uint16_t kOpTypeBool = 20;
constexpr std::uint16_t kOpTypeInt = 21;
constexpr std::uint16_t kOpTypeVector = 23;
constexpr std::uint16_t kOpTypeArray = 28;
constexpr std::uint16_t kOpTypeStruct = 30;
constexpr std::uint16_t kOpTypePointer = 32;
constexpr std::uint16_t kOpTypeFunction = 33;
constexpr std::uint16_t kOpConstantTrue = 41;
constexpr std::uint16_t kOpConstant = 43;
constexpr std::uint16_t kOpFunction = 55;
constexpr std::uint16_t kOpFunctionParameter = 56;
constexpr std::uint16_t kOpFunctionEnd = 57;
constexpr std::uint16_t kOpVariable = 59;
constexpr std::uint16_t kOpLoad = 61;
constexpr std::uint16_t kOpAccessChain = 65;
constexpr std::uint16_t kOpLoopMerge = 246;
constexpr std::uint16_t kOpSelectionMerge = 247;
constexpr std::uint16_t kOpLabel = 248;
constexpr std::uint16_t kOpBranch = 249;
constexpr std::uint16_t kOpBranchConditional = 250;
constexpr std::uint16_t kOpReturn = 253;

// Storage classes / execution models / controls used as literal operands.
constexpr std::uint32_t kStorageUniform = 2;
constexpr std::uint32_t kStorageFunction = 7;
constexpr std::uint32_t kModelGLSLCompute = 5;

inline std::vector<std::uint32_t> packString(const std::string& text) {
    std::string bytes = text;
    bytes.push_back('\0');
    std::size_t word_count = (bytes.size() + 3) / 4;
    std::vector<std::uint32_t> words(word_count, 0);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        words[i / 4] |= static_cast<std::uint32_t>(
                            static_cast<unsigned char>(bytes[i]))
                        << (8 * (i % 4));
    }
    return words;
}

class SpvBuilder {
public:
    explicit SpvBuilder(std::uint32_t version = 0x00010600u,
                        std::uint32_t generator = 0x53505654u /*"SPVT"*/) {
        words_.push_back(kMagic);
        words_.push_back(version);
        words_.push_back(generator);
        words_.push_back(0); // bound placeholder
        words_.push_back(0); // schema
    }

    std::uint32_t allocId() { return next_id_++; }

    std::uint32_t nextId() const { return next_id_; }

    void setBound(std::uint32_t bound) { words_[3] = bound; }

    // Set the bound to one past the highest allocated id.
    void finishBound() { words_[3] = next_id_; }

    void emit(std::uint16_t opcode,
             std::initializer_list<std::uint32_t> operands = {}) {
        emitWords(opcode, std::vector<std::uint32_t>(operands));
    }

    void emitWords(std::uint16_t opcode, const std::vector<std::uint32_t>& operands) {
        std::uint32_t word_count = 1u + static_cast<std::uint32_t>(operands.size());
        words_.push_back((word_count << 16) | opcode);
        for (std::uint32_t word : operands) words_.push_back(word);
    }

    // Emit an instruction whose defining id is its first operand word
    // (OpType*, OpLabel, OpExtInstImport, OpString, ...).
    std::uint32_t defineIdOnly(std::uint16_t opcode,
                               std::initializer_list<std::uint32_t> tail = {}) {
        std::uint32_t id = allocId();
        std::vector<std::uint32_t> operands;
        operands.reserve(1 + tail.size());
        operands.push_back(id);
        for (std::uint32_t word : tail) operands.push_back(word);
        emitWords(opcode, operands);
        return id;
    }

    // Emit a result-producing instruction: result type then result id.
    std::uint32_t defineResult(std::uint16_t opcode, std::uint32_t result_type,
                               std::initializer_list<std::uint32_t> tail = {}) {
        std::uint32_t id = allocId();
        std::vector<std::uint32_t> operands;
        operands.reserve(2 + tail.size());
        operands.push_back(result_type);
        operands.push_back(id);
        for (std::uint32_t word : tail) operands.push_back(word);
        emitWords(opcode, operands);
        return id;
    }

    std::uint32_t label() { return defineIdOnly(kOpLabel); }

    const std::vector<std::uint32_t>& words() const { return words_; }
    std::vector<std::uint32_t>& mutableWords() { return words_; }

    std::vector<std::uint8_t> bytesLittleEndian() const {
        std::vector<std::uint8_t> bytes(words_.size() * 4);
        for (std::size_t i = 0; i < words_.size(); ++i) {
            for (std::uint32_t byte = 0; byte < 4; ++byte) {
                bytes[i * 4 + byte] =
                    static_cast<std::uint8_t>((words_[i] >> (8 * byte)) & 0xFFu);
            }
        }
        return bytes;
    }

    // Serialize as big-endian words (used to exercise endian detection).
    std::vector<std::uint8_t> bytesBigEndian() const {
        std::vector<std::uint8_t> bytes(words_.size() * 4);
        for (std::size_t i = 0; i < words_.size(); ++i) {
            for (std::uint32_t byte = 0; byte < 4; ++byte) {
                bytes[i * 4 + byte] = static_cast<std::uint8_t>(
                    (words_[i] >> (8 * (3 - byte))) & 0xFFu);
            }
        }
        return bytes;
    }

private:
    std::vector<std::uint32_t> words_;
    std::uint32_t next_id_ = 1;
};

} // namespace spvtest
