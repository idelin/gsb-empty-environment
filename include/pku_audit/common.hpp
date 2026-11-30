#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pku_audit {

inline constexpr std::size_t kPkeyCount = 16;
inline constexpr std::uint32_t kPageSize = 4096U;
inline constexpr std::uint64_t kAddressMax = ~std::uint64_t(0);

enum class Severity {
    kInfo,
    kWarning,
    kViolation,
};

struct Finding {
    Severity severity;
    std::string code;
    std::string message;
    std::size_t offset;
    std::size_t index;
};

class AuditReport {
public:
    void add(Severity severity,
             std::string code,
             std::string message,
             std::size_t offset = 0,
             std::size_t index = 0) {
        findings_.push_back(Finding{severity,
                                    std::move(code),
                                    std::move(message),
                                    offset,
                                    index});
    }

    bool ok() const noexcept {
        for (const Finding& finding : findings_) {
            if (finding.severity == Severity::kViolation) {
                return false;
            }
        }
        return true;
    }

    bool hasViolation() const noexcept { return !ok(); }

    const std::vector<Finding>& findings() const noexcept {
        return findings_;
    }

    std::size_t count(const std::string& code) const noexcept {
        std::size_t total = 0;
        for (const Finding& finding : findings_) {
            if (finding.code == code) {
                ++total;
            }
        }
        return total;
    }

    const Finding* first(const std::string& code) const noexcept {
        for (const Finding& finding : findings_) {
            if (finding.code == code) {
                return &finding;
            }
        }
        return nullptr;
    }

    void append(const AuditReport& other) {
        for (const Finding& finding : other.findings_) {
            findings_.push_back(finding);
        }
    }

private:
    std::vector<Finding> findings_;
};

namespace codes {

inline constexpr const char* kVmaEmpty = "VMA-EMPTY";
inline constexpr const char* kVmaWrap = "VMA-WRAP";
inline constexpr const char* kVmaAlign = "VMA-ALIGN";
inline constexpr const char* kVmaPkeyRange = "VMA-PKEY-RANGE";
inline constexpr const char* kVmaSensitiveNoPkey = "VMA-SENSITIVE-NO-PKEY";
inline constexpr const char* kVmaSensitivePkey0 = "VMA-SENSITIVE-PKEY0";
inline constexpr const char* kVmaPageShare = "VMA-PAGE-SHARE";
inline constexpr const char* kVmaPkeyShare = "VMA-PKEY-SHARE";

inline constexpr const char* kScanWrPkru = "SCAN-WRPKRU";
inline constexpr const char* kScanRdPkru = "SCAN-RDPKRU";
inline constexpr const char* kScanXrstor = "SCAN-XRSTOR";
inline constexpr const char* kScanXrstors = "SCAN-XRSTORS";

inline constexpr const char* kTrNoWrPkru = "TR-NO-WRPKRU";
inline constexpr const char* kTrEaxUnvalidated = "TR-EAX-UNVALIDATED";
inline constexpr const char* kTrEaxMask = "TR-EAX-MASK";
inline constexpr const char* kTrEaxCheck = "TR-EAX-CHECK";
inline constexpr const char* kTrEcxNonzero = "TR-ECX-NONZERO";
inline constexpr const char* kTrEdxNonzero = "TR-EDX-NONZERO";
inline constexpr const char* kTrUnknownInstr = "TR-UNKNOWN-INSTR";
inline constexpr const char* kTrXrstor = "TR-XRSTOR";
inline constexpr const char* kTrXrstors = "TR-XRSTORS";

inline constexpr const char* kSmProtectedPkey0 = "SM-PROTECTED-PKEY0";
inline constexpr const char* kSmAdMiss = "SM-AD-MISS";
inline constexpr const char* kSmWdMiss = "SM-WD-MISS";
inline constexpr const char* kSmChildAdMiss = "SM-CHILD-AD-MISS";
inline constexpr const char* kSmChildWriteLeak = "SM-CHILD-WRITE-LEAK";
inline constexpr const char* kSmSigAdMiss = "SM-SIG-AD-MISS";
inline constexpr const char* kSmSigWriteLeak = "SM-SIG-WRITE-LEAK";

}  // namespace codes

constexpr bool isPageAligned(std::uint64_t value) noexcept {
    return (value & (static_cast<std::uint64_t>(kPageSize) - 1U)) == 0U;
}

constexpr std::uint32_t accessDisableBit(unsigned pkey) noexcept {
    return static_cast<std::uint32_t>(1U << (pkey * 2U));
}

constexpr std::uint32_t writeDisableBit(unsigned pkey) noexcept {
    return static_cast<std::uint32_t>(1U << (pkey * 2U + 1U));
}

constexpr bool pkeyInRange(int pkey) noexcept {
    return pkey >= 0 && pkey < static_cast<int>(kPkeyCount);
}

const char* libraryVersion() noexcept;
int libraryVersionNumber() noexcept;

}  // namespace pku_audit
