#include "bpf_internal.hpp"

namespace seccomp_verifier {

std::uint32_t runClassicBpf(const std::vector<SockFilter> &program,
                            const SeccompData &data,
                            std::vector<std::size_t> *trace) {
    using namespace internal;

    std::uint32_t accumulator = 0; // A
    std::uint32_t indexRegister = 0; // X
    std::array<std::uint32_t, kScratchWords> scratch{}; // M[0..15]

    const auto readWord = [&](std::uint32_t byteOffset) -> std::uint32_t {
        return data.words[byteOffset / 4u];
    };

    const auto readHalf = [&](std::uint32_t byteOffset) -> std::uint32_t {
        const std::uint32_t word = data.words[byteOffset / 4u];
        const std::uint32_t shift = (byteOffset & 3u) * 8u;
        return (logicalShiftRight(word, shift)) & 0xFFFFu;
    };

    const auto readByte = [&](std::uint32_t byteOffset) -> std::uint32_t {
        const std::uint32_t word = data.words[byteOffset / 4u];
        const std::uint32_t shift = (byteOffset & 3u) * 8u;
        return (logicalShiftRight(word, shift)) & 0xFFu;
    };

    std::size_t pc = 0;
    while (pc < program.size()) {
        const SockFilter &ins = program[pc];
        if (trace != nullptr) {
            trace->push_back(pc);
        }

        const std::uint16_t code = ins.code;
        const std::size_t nextPc = pc + 1;

        switch (bpfClass(code)) {
        case kBPF_LD: {
            const std::uint16_t sizeClass = bpfSize(code);
            const std::uint16_t mode = bpfMode(code);
            switch (mode) {
            case kBPF_IMM:
                accumulator = ins.k;
                break;
            case kBPF_ABS:
                if (sizeClass == kBPF_W) {
                    accumulator = readWord(ins.k);
                } else if (sizeClass == kBPF_H) {
                    accumulator = readHalf(ins.k);
                } else {
                    accumulator = readByte(ins.k);
                }
                break;
            case kBPF_IND: {
                const std::uint32_t offset = ins.k + indexRegister;
                if (sizeClass == kBPF_W) {
                    accumulator = readWord(offset);
                } else if (sizeClass == kBPF_H) {
                    accumulator = readHalf(offset);
                } else {
                    accumulator = readByte(offset);
                }
                break;
            }
            case kBPF_MEM:
                if (ins.k < kScratchWords) {
                    accumulator = scratch[ins.k];
                }
                break;
            case kBPF_LEN:
                accumulator = kSeccompDataSize;
                break;
            case kBPF_MSH:
                accumulator = (readByte(ins.k) & 0x0Fu) * 4u;
                break;
            default:
                return accumulator;
            }
            pc = nextPc;
            break;
        }
        case kBPF_LDX: {
            const std::uint16_t sizeClass = bpfSize(code);
            const std::uint16_t mode = bpfMode(code);
            if (mode == kBPF_IMM) {
                indexRegister = ins.k;
            } else if (mode == kBPF_MEM && ins.k < kScratchWords) {
                indexRegister = scratch[ins.k];
            } else if (sizeClass == kBPF_B && mode == kBPF_MSH) {
                indexRegister = (readByte(ins.k) & 0x0Fu) * 4u;
            }
            pc = nextPc;
            break;
        }
        case kBPF_ST:
            if (ins.k < kScratchWords) {
                scratch[ins.k] = accumulator;
            }
            pc = nextPc;
            break;
        case kBPF_STX:
            if (ins.k < kScratchWords) {
                scratch[ins.k] = indexRegister;
            }
            pc = nextPc;
            break;
        case kBPF_ALU: {
            const std::uint32_t source =
                bpfSrc(code) == kBPF_X ? indexRegister : ins.k;
            accumulator = aluExecute(bpfOp(code), accumulator, source);
            pc = nextPc;
            break;
        }
        case kBPF_MISC:
            if (code == static_cast<std::uint16_t>(kBPF_MISC | kBPF_TAX)) {
                indexRegister = accumulator;
            } else if (code ==
                       static_cast<std::uint16_t>(kBPF_MISC | kBPF_TXA)) {
                accumulator = indexRegister;
            }
            pc = nextPc;
            break;
        case kBPF_JMP: {
            const std::uint16_t op = bpfOp(code);
            if (op == kBPF_JA) {
                const std::uint64_t target =
                    static_cast<std::uint64_t>(pc) + 1u + ins.k;
                if (target >= program.size()) {
                    return accumulator;
                }
                pc = static_cast<std::size_t>(target);
                break;
            }

            const std::uint32_t operand =
                bpfSrc(code) == kBPF_X ? indexRegister : ins.k;
            bool taken = false;
            switch (op) {
            case kBPF_JEQ: taken = accumulator == operand; break;
            case kBPF_JGT: taken = accumulator > operand; break;
            case kBPF_JGE: taken = accumulator >= operand; break;
            case kBPF_JSET: taken = (accumulator & operand) != 0u; break;
            default: return accumulator;
            }
            const std::uint8_t offset = taken ? ins.jt : ins.jf;
            const std::uint64_t target =
                static_cast<std::uint64_t>(pc) + 1u +
                static_cast<std::uint32_t>(offset);
            if (target >= program.size()) {
                return accumulator;
            }
            pc = static_cast<std::size_t>(target);
            break;
        }
        case kBPF_RET: {
            if (bpfRval(code) == kBPF_RVAL_A) {
                return accumulator;
            }
            return ins.k;
        }
        default:
            return accumulator;
        }
    }
    return accumulator;
}

} // namespace seccomp_verifier
