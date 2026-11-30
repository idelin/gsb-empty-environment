#pragma once

#include "code_scanner.hpp"
#include "common.hpp"

#include <cstddef>
#include <cstdint>

namespace pku_audit {

enum class EaxValidation {
    kUnknown,
    kImmediate,
    kMasked,
    kChecked,
};

struct TrampolinePolicy {
    const int* protectedPkeys = nullptr;
    std::size_t protectedPkeyCount = 0;
    bool requireImmediateDenyMask = true;
    bool requireAndMask = true;
    bool requireCheckBranch = true;
};

struct TrampolineResult {
    AuditReport report;
    std::size_t wrpkruCount = 0;
};

namespace detail {

inline std::uint32_t protectedDenyMask(const int* pkeys,
                                       std::size_t count) noexcept {
    std::uint32_t mask = 0U;
    for (std::size_t i = 0; i < count; ++i) {
        if (pkeyInRange(pkeys[i])) {
            const unsigned pkey = static_cast<unsigned>(pkeys[i]);
            mask |= accessDisableBit(pkey) | writeDisableBit(pkey);
        }
    }
    return mask;
}

inline std::size_t modrmFragmentLength(const std::uint8_t* data,
                                       std::size_t pos,
                                       std::size_t size) noexcept {
    if (pos >= size) {
        return 0;
    }
    const std::uint8_t modrm = data[pos];
    const std::uint8_t mod = static_cast<std::uint8_t>(modrm & 0xC0U);
    const std::uint8_t rm = static_cast<std::uint8_t>(modrm & 0x07U);
    std::size_t consumed = 1U;

    if (mod != 0xC0U) {
        if (rm == 0x04U) {
            if (pos + consumed >= size) {
                return 0;
            }
            ++consumed;
        }
        if (mod == 0x00U && rm == 0x05U) {
            consumed += 4U;
        } else if (mod == 0x40U) {
            consumed += 1U;
        } else if (mod == 0x80U) {
            consumed += 4U;
        }
    }

    if (pos + consumed > size) {
        return 0;
    }
    return consumed;
}

inline constexpr bool isPrefixByte(std::uint8_t byte) noexcept {
    switch (byte) {
        case 0x26U:
        case 0x2EU:
        case 0x36U:
        case 0x3EU:
        case 0x64U:
        case 0x65U:
        case 0x66U:
        case 0x67U:
        case 0xF0U:
        case 0xF2U:
        case 0xF3U:
            return true;
        default:
            return false;
    }
}

inline constexpr bool isRexByte(std::uint8_t byte) noexcept {
    return (byte & 0xF0U) == 0x40U;
}

inline constexpr std::uint32_t signExtendImm8(std::uint8_t imm) noexcept {
    return static_cast<std::uint32_t>(
        static_cast<std::int32_t>(static_cast<std::int8_t>(imm)));
}

inline bool landsOnFault(const std::uint8_t* data,
                         std::size_t size,
                         std::size_t target) noexcept {
    if (target + 1U >= size) {
        return false;
    }
    if (data[target] == 0xF4U) {
        return true;
    }
    return data[target] == 0x0FU && data[target + 1U] == 0x0BU;
}

}  // namespace detail

inline TrampolineResult auditTrampoline(const std::uint8_t* data,
                                        std::size_t size,
                                        const TrampolinePolicy& policy) {
    TrampolineResult result;
    AuditReport& report = result.report;

    if (data == nullptr || size == 0U) {
        report.add(Severity::kViolation, codes::kTrNoWrPkru,
                   "trampoline byte stream is empty");
        return result;
    }

    const std::uint32_t protectedMask = detail::protectedDenyMask(
        policy.protectedPkeys, policy.protectedPkeyCount);

    EaxValidation eaxState = EaxValidation::kUnknown;
    bool ecxZeroKnown = false;
    bool edxZeroKnown = false;
    bool checkHasFaultBranch = false;

    const auto invalidateState = [&]() {
        eaxState = EaxValidation::kUnknown;
        ecxZeroKnown = false;
        edxZeroKnown = false;
        checkHasFaultBranch = false;
    };

    const auto maskCoversProtected = [&](std::uint32_t mask) {
        return (mask & protectedMask) == protectedMask;
    };

    std::size_t pos = 0U;
    while (pos < size) {
        const std::size_t start = pos;
        bool rexPresent = false;
        std::uint8_t rex = 0U;
        while (pos < size &&
               (detail::isPrefixByte(data[pos]) ||
                detail::isRexByte(data[pos]))) {
            if (detail::isRexByte(data[pos])) {
                rexPresent = true;
                rex = data[pos];
            }
            ++pos;
        }
        if (pos >= size) {
            report.add(Severity::kViolation, codes::kTrUnknownInstr,
                       "truncated prefix sequence", start);
            break;
        }

        const std::uint8_t opcode = data[pos];

        if (opcode == 0x0FU) {
            if (pos + 2U < size && data[pos + 1U] == 0x01U) {
                const std::uint8_t modrm = data[pos + 2U];
                if (modrm == 0xEFU) {
                    ++result.wrpkruCount;
                    bool legal = true;
                    if (eaxState == EaxValidation::kUnknown) {
                        report.add(Severity::kViolation,
                                   codes::kTrEaxUnvalidated,
                                   "WRPKRU with no provably legal EAX mask",
                                   start);
                        legal = false;
                    } else if (eaxState == EaxValidation::kChecked &&
                               policy.requireCheckBranch &&
                               !checkHasFaultBranch) {
                        report.add(Severity::kViolation,
                                   codes::kTrEaxCheck,
                                   "EAX TEST/CMP is not followed by a "
                                   "faulting conditional branch",
                                   start);
                        legal = false;
                    }
                    if (!ecxZeroKnown) {
                        report.add(Severity::kViolation,
                                   codes::kTrEcxNonzero,
                                   "ECX is not provably zero before WRPKRU",
                                   start);
                        legal = false;
                    }
                    if (!edxZeroKnown) {
                        report.add(Severity::kViolation,
                                   codes::kTrEdxNonzero,
                                   "EDX is not provably zero before WRPKRU",
                                   start);
                        legal = false;
                    }
                    if (legal) {
                        report.add(Severity::kInfo, "TR-WRPKRU-OK",
                                   "WRPKRU preceded by legal EAX/ECX/EDX "
                                   "constraints",
                                   start);
                    }
                    pos += 3U;
                    continue;
                }
                if (modrm == 0xEEU) {
                    eaxState = EaxValidation::kUnknown;
                    checkHasFaultBranch = false;
                    pos += 3U;
                    continue;
                }
                if (detail::modrmRegIs(modrm, detail::kModrmReg3)) {
                    report.add(Severity::kViolation, codes::kTrXrstors,
                               "XRSTORS may reload PKRU from xsave state",
                               start);
                    pos += 3U;
                    continue;
                }
                report.add(Severity::kViolation,
                           codes::kTrUnknownInstr,
                           "unsupported 0F 01 group instruction", start);
                pos += 3U;
                invalidateState();
                continue;
            }

            if (pos + 2U < size && data[pos + 1U] == 0xAEU &&
                detail::modrmRegIs(data[pos + 2U],
                                   detail::kModrmReg5)) {
                report.add(Severity::kViolation, codes::kTrXrstor,
                           "XRSTOR may reload PKRU from xsave state",
                           start);
                pos += 3U;
                continue;
            }

            if (pos + 1U < size && data[pos + 1U] == 0x0BU) {
                pos += 2U;
                continue;
            }

            if (pos + 1U < size && data[pos + 1U] == 0x1FU) {
                const std::size_t fragment = detail::modrmFragmentLength(
                    data, pos + 2U, size);
                if (fragment == 0U) {
                    report.add(Severity::kViolation,
                               codes::kTrUnknownInstr,
                               "truncated NOP", start);
                    break;
                }
                pos += 2U + fragment;
                continue;
            }

            if (pos + 1U < size && data[pos + 1U] >= 0x80U &&
                data[pos + 1U] <= 0x8FU && pos + 6U <= size) {
                if (eaxState == EaxValidation::kChecked) {
                    std::uint32_t relUnsigned = 0U;
                    for (int shift = 0; shift < 4; ++shift) {
                        relUnsigned |=
                            static_cast<std::uint32_t>(
                                data[pos + 2U +
                                     static_cast<std::size_t>(shift)])
                            << (shift * 8);
                    }
                    const std::int32_t rel =
                        static_cast<std::int32_t>(relUnsigned);
                    const std::size_t next = pos + 6U;
                    const std::size_t target =
                        static_cast<std::size_t>(
                            static_cast<std::int64_t>(next) +
                            static_cast<std::int64_t>(rel));
                    checkHasFaultBranch =
                        detail::landsOnFault(data, size, target) ||
                        detail::landsOnFault(data, size, next);
                    if (policy.requireCheckBranch &&
                        !checkHasFaultBranch) {
                        report.add(Severity::kViolation,
                                   codes::kTrEaxCheck,
                                   "near conditional branch after EAX "
                                   "check does not lead to UD2/HLT",
                                   start);
                    }
                }
                pos += 6U;
                continue;
            }

            report.add(Severity::kViolation, codes::kTrUnknownInstr,
                       "unsupported two-byte opcode", start);
            ++pos;
            invalidateState();
            continue;
        }

        if (opcode == 0xF4U || opcode == 0xCCU || opcode == 0x90U ||
            opcode == 0xC3U) {
            ++pos;
            continue;
        }

        if (opcode == 0xC2U) {
            pos += 3U;
            continue;
        }

        if (opcode == 0xEBU) {
            pos += 2U;
            continue;
        }

        if (opcode == 0xE9U) {
            pos += 5U;
            continue;
        }

        if (opcode == 0xE8U) {
            pos += 5U;
            invalidateState();
            continue;
        }

        if (opcode >= 0x50U && opcode <= 0x57U) {
            ++pos;
            continue;
        }

        if (opcode >= 0x58U && opcode <= 0x5FU) {
            const bool rexExtendsReg =
                rexPresent && (rex & 0x01U) != 0U;
            const unsigned regId = static_cast<unsigned>(
                static_cast<unsigned>(opcode - 0x58U) |
                (rexExtendsReg ? 8U : 0U));
            if (regId == 0U) {
                eaxState = EaxValidation::kUnknown;
                checkHasFaultBranch = false;
            } else if (regId == 1U) {
                ecxZeroKnown = false;
            } else if (regId == 2U) {
                edxZeroKnown = false;
            }
            ++pos;
            continue;
        }

        if (opcode >= 0xB8U && opcode <= 0xBFU && pos + 5U <= size) {
            const bool rexExtendsReg =
                rexPresent && (rex & 0x01U) != 0U;
            const unsigned regId = static_cast<unsigned>(
                static_cast<unsigned>(opcode - 0xB8U) |
                (rexExtendsReg ? 8U : 0U));
            std::uint32_t imm = 0U;
            for (int shift = 0; shift < 4; ++shift) {
                imm |= static_cast<std::uint32_t>(
                           data[pos + 1U +
                                static_cast<std::size_t>(shift)])
                       << (shift * 8);
            }
            if (regId == 0U) {
                if (policy.requireImmediateDenyMask &&
                    !maskCoversProtected(imm)) {
                    report.add(Severity::kViolation, codes::kTrEaxMask,
                               "MOV EAX immediate is not a full deny mask "
                               "for the protected keys",
                               start);
                }
                eaxState = EaxValidation::kImmediate;
                checkHasFaultBranch = false;
            } else if (regId == 1U) {
                ecxZeroKnown = (imm == 0U);
            } else if (regId == 2U) {
                edxZeroKnown = (imm == 0U);
            }
            pos += 5U;
            continue;
        }

        // MOV r/m32, imm32 (C7 /0 id)
        if (opcode == 0xC7U && pos + 1U < size) {
            const std::uint8_t modrm = data[pos + 1U];
            const std::size_t fragment = detail::modrmFragmentLength(
                data, pos + 1U, size);
            if (fragment == 0U) {
                report.add(Severity::kViolation, codes::kTrUnknownInstr,
                           "truncated MOV imm32", start);
                break;
            }
            const std::size_t immPos = pos + 1U + fragment;
            if (immPos + 4U > size) {
                report.add(Severity::kViolation, codes::kTrUnknownInstr,
                           "missing MOV imm32 immediate", start);
                break;
            }
            const unsigned regField =
                static_cast<unsigned>((modrm >> 3U) & 0x07U);
            const std::uint8_t mod =
                static_cast<std::uint8_t>(modrm & 0xC0U);
            const unsigned rmField =
                static_cast<unsigned>(modrm & 0x07U);
            if (regField != 0U || mod != 0xC0U) {
                report.add(Severity::kViolation, codes::kTrUnknownInstr,
                           "only register-form C7 /0 MOV is supported",
                           start);
                invalidateState();
                pos = immPos + 4U;
                continue;
            }

            std::uint32_t imm = 0U;
            for (int shift = 0; shift < 4; ++shift) {
                imm |= static_cast<std::uint32_t>(
                           data[immPos +
                                static_cast<std::size_t>(shift)])
                       << (shift * 8);
            }
            const bool rexExtendsRm =
                rexPresent && (rex & 0x01U) != 0U;
            const unsigned regId =
                rmField | (rexExtendsRm ? 8U : 0U);
            if (regId == 0U) {
                if (policy.requireImmediateDenyMask &&
                    !maskCoversProtected(imm)) {
                    report.add(Severity::kViolation, codes::kTrEaxMask,
                               "MOV EAX, imm32 is not a full deny mask "
                               "for the protected keys",
                               start);
                }
                eaxState = EaxValidation::kImmediate;
                checkHasFaultBranch = false;
            } else if (regId == 1U) {
                ecxZeroKnown = (imm == 0U);
            } else if (regId == 2U) {
                edxZeroKnown = (imm == 0U);
            }
            pos = immPos + 4U;
            continue;
        }

        if (opcode == 0x31U || opcode == 0x33U ||
            opcode == 0x29U || opcode == 0x2BU) {
            if (pos + 1U >= size) {
                break;
            }
            const std::uint8_t modrm = data[pos + 1U];
            const std::size_t fragment = detail::modrmFragmentLength(
                data, pos + 1U, size);
            if (fragment == 0U) {
                report.add(Severity::kViolation, codes::kTrUnknownInstr,
                           "truncated XOR/SUB", start);
                break;
            }
            const std::uint8_t mod =
                static_cast<std::uint8_t>(modrm & 0xC0U);
            const unsigned regField =
                static_cast<unsigned>((modrm >> 3U) & 0x07U);
            const unsigned rmField =
                static_cast<unsigned>(modrm & 0x07U);
            if (mod == 0xC0U && regField == rmField) {
                const bool rexExtendsRm =
                    rexPresent && (rex & 0x01U) != 0U;
                const unsigned regId =
                    rmField | (rexExtendsRm ? 8U : 0U);
                if (regId == 0U) {
                    eaxState = EaxValidation::kUnknown;
                    checkHasFaultBranch = false;
                } else if (regId == 1U) {
                    ecxZeroKnown = true;
                } else if (regId == 2U) {
                    edxZeroKnown = true;
                }
                pos += 1U + fragment;
                continue;
            }
            report.add(Severity::kViolation, codes::kTrUnknownInstr,
                       "only self-zero XOR/SUB idioms are allowed in the "
                       "trampoline",
                       start);
            pos += 1U + fragment;
            invalidateState();
            continue;
        }

        // AND EAX, imm32 (25 /r)
        if (opcode == 0x25U && pos + 5U <= size) {
            std::uint32_t imm = 0U;
            for (int shift = 0; shift < 4; ++shift) {
                imm |= static_cast<std::uint32_t>(
                           data[pos + 1U +
                                static_cast<std::size_t>(shift)])
                       << (shift * 8);
            }
            if (policy.requireAndMask && !maskCoversProtected(imm)) {
                report.add(Severity::kViolation, codes::kTrEaxMask,
                           "AND EAX mask does not keep the protected "
                           "AD/WD bits set",
                           start);
            }
            eaxState = EaxValidation::kMasked;
            checkHasFaultBranch = false;
            pos += 5U;
            continue;
        }

        // AND r/m32, imm8 (83 /4 ib)
        if (opcode == 0x83U && pos + 1U < size) {
            const std::uint8_t modrm = data[pos + 1U];
            const std::size_t fragment = detail::modrmFragmentLength(
                data, pos + 1U, size);
            if (fragment == 0U) {
                report.add(Severity::kViolation, codes::kTrUnknownInstr,
                           "truncated AND", start);
                break;
            }
            const std::size_t immPos = pos + 1U + fragment;
            if (immPos >= size) {
                report.add(Severity::kViolation, codes::kTrUnknownInstr,
                           "missing AND immediate", start);
                break;
            }
            const unsigned regField =
                static_cast<unsigned>((modrm >> 3U) & 0x07U);
            const unsigned rmField =
                static_cast<unsigned>(modrm & 0x07U);
            const std::uint8_t mod =
                static_cast<std::uint8_t>(modrm & 0xC0U);
            if (regField == 4U && mod == 0xC0U && rmField == 0U) {
                const std::uint32_t imm =
                    detail::signExtendImm8(data[immPos]);
                if (policy.requireAndMask &&
                    !maskCoversProtected(imm)) {
                    report.add(Severity::kViolation, codes::kTrEaxMask,
                               "AND EAX, imm8 mask does not keep the "
                               "protected AD/WD bits set",
                               start);
                }
                eaxState = EaxValidation::kMasked;
                checkHasFaultBranch = false;
            } else {
                report.add(Severity::kViolation, codes::kTrUnknownInstr,
                           "only AND EAX, imm8 is supported for group 83",
                           start);
                invalidateState();
            }
            pos = immPos + 1U;
            continue;
        }

        // CMP EAX, imm32 (3D id) and TEST EAX, imm32 (A9 id)
        if ((opcode == 0x3DU || opcode == 0xA9U) && pos + 5U <= size) {
            std::uint32_t imm = 0U;
            for (int shift = 0; shift < 4; ++shift) {
                imm |= static_cast<std::uint32_t>(
                           data[pos + 1U +
                                static_cast<std::size_t>(shift)])
                       << (shift * 8);
            }
            if (!maskCoversProtected(imm)) {
                report.add(Severity::kViolation, codes::kTrEaxMask,
                           "EAX check immediate does not cover the "
                           "protected AD/WD bits",
                           start);
            }
            eaxState = EaxValidation::kChecked;
            checkHasFaultBranch = false;
            pos += 5U;
            continue;
        }

        // Jcc rel8 (70..7F): branch target or fall-through must fault
        if (opcode >= 0x70U && opcode <= 0x7FU && pos + 2U <= size) {
            if (eaxState == EaxValidation::kChecked) {
                const std::int8_t rel =
                    static_cast<std::int8_t>(data[pos + 1U]);
                const std::size_t next = pos + 2U;
                const std::size_t target =
                    static_cast<std::size_t>(
                        static_cast<std::int64_t>(next) +
                        static_cast<std::int64_t>(rel));
                checkHasFaultBranch =
                    detail::landsOnFault(data, size, target) ||
                    detail::landsOnFault(data, size, next);
                if (policy.requireCheckBranch && !checkHasFaultBranch) {
                    report.add(Severity::kViolation, codes::kTrEaxCheck,
                               "conditional branch after EAX check does "
                               "not lead to UD2/HLT",
                               start);
                }
            }
            pos += 2U;
            continue;
        }

        report.add(Severity::kViolation, codes::kTrUnknownInstr,
                   "instruction is outside the trampoline whitelist",
                   start);
        invalidateState();
        ++pos;
    }

    if (result.wrpkruCount == 0U) {
        report.add(Severity::kViolation, codes::kTrNoWrPkru,
                   "trampoline does not contain any WRPKRU instruction");
    }

    return result;
}

}  // namespace pku_audit
