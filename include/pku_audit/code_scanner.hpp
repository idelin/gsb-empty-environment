#pragma once

#include "common.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pku_audit {

enum class CodeMatchKind {
    kWrPkru,
    kRdPkru,
    kXrstor,
    kXrstors,
};

struct CodeMatch {
    CodeMatchKind kind;
    std::size_t offset;
    std::size_t length;
    std::uint8_t modrm;
    bool registerForm;
};

enum class SegmentTrust {
    kUntrusted,
    kTrusted,
};

struct ExecutableSegment {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    SegmentTrust trust = SegmentTrust::kUntrusted;
    std::string name;
};

namespace detail {

constexpr std::uint8_t kModrmRegMask = 0x38U;
constexpr std::uint8_t kModrmModMask = 0xC0U;
constexpr std::uint8_t kModrmReg3 = 0x18U;
constexpr std::uint8_t kModrmReg5 = 0x28U;
constexpr std::uint8_t kModrmMod3 = 0xC0U;

constexpr bool modrmRegIs(std::uint8_t modrm, std::uint8_t regField) noexcept {
    return (modrm & kModrmRegMask) == regField;
}

constexpr bool isRegisterForm(std::uint8_t modrm) noexcept {
    return (modrm & kModrmModMask) == kModrmMod3;
}

}  // namespace detail

// Scans every byte offset of a raw x86-64 executable stream, including
// misaligned offsets that split a real instruction, so a PKRU/xsave-state
// gadget hidden inside another instruction's immediate bytes cannot be
// missed by linear instruction decoding.
inline std::vector<CodeMatch> scanExecutableBytes(const std::uint8_t* data,
                                                  std::size_t size) {
    std::vector<CodeMatch> matches;
    if (data == nullptr || size < 3U) {
        return matches;
    }

    for (std::size_t i = 0; i + 2U < size; ++i) {
        if (data[i] != 0x0FU) {
            continue;
        }

        const std::uint8_t second = data[i + 1U];
        const std::uint8_t modrm = data[i + 2U];

        if (second == 0x01U) {
            if (modrm == 0xEFU) {
                matches.push_back(
                    CodeMatch{CodeMatchKind::kWrPkru, i, 3U, modrm, true});
                continue;
            }
            if (modrm == 0xEEU) {
                matches.push_back(
                    CodeMatch{CodeMatchKind::kRdPkru, i, 3U, modrm, true});
                continue;
            }
            // 0F 01 /3 = XRSTORS (memory form required by the architecture;
            // a register form is invalid but is flagged fail-closed).
            if (detail::modrmRegIs(modrm, detail::kModrmReg3)) {
                matches.push_back(
                    CodeMatch{CodeMatchKind::kXrstors, i, 3U, modrm,
                              detail::isRegisterForm(modrm)});
            }
        } else if (second == 0xAEU) {
            // 0F AE /5 = XRSTOR, which can reload PKRU from the xsave
            // state component when CR4.PKE is enabled.
            if (detail::modrmRegIs(modrm, detail::kModrmReg5)) {
                matches.push_back(
                    CodeMatch{CodeMatchKind::kXrstor, i, 3U, modrm,
                              detail::isRegisterForm(modrm)});
            }
        }
    }

    return matches;
}

// Audits one executable segment. Untrusted segments must contain zero
// PKRU/xsave-state touching byte sequences; trusted segments may use
// WRPKRU/RDPKRU but never XRSTOR/XRSTORS.
AuditReport auditExecutableSegment(const ExecutableSegment& segment);

}  // namespace pku_audit
