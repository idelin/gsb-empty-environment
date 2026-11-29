// SPDX-License-Identifier: MIT
// acpivfy/report.hpp - structured diagnostics produced by the verification lib.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace acpivfy {

enum class Severity { kWarning, kError };

// Stable, machine-readable diagnostic codes.
enum class Code {
    kOk = 0,

    // Generic / SDT header.
    kSdtTruncated = 1,
    kSdtBadLength = 2,
    kSdtBadChecksum = 3,
    kSdtOversized = 4,
    kUnknownTable = 5,

    // DMAR.
    kDmarEntryTruncated = 100,
    kDmarZeroLength = 101,
    kDmarEntryOverflow = 102,
    kDmarBadHaw = 103,
    kIntrRemapDisabled = 104,
    kX2apicOptOutSet = 105,
    kDrhdBadBase = 106,
    kDrhdNotMmio = 107,
    kDrhdDuplicateIncludeAll = 108,
    kDrhdMissingIncludeAll = 109,
    kScopeTruncated = 110,
    kScopeBadLength = 111,
    kScopeUnknownType = 112,
    kScopeBadPath = 113,
    kScopeOddPath = 114,
    kUnknownDmarType = 115,

    // IVRS.
    kIvhdTruncated = 200,
    kIvhdUnknownType = 201,
    kIvhdEntryTruncated = 202,
    kIvhdBadEntryType = 203,
    kIvmdTruncated = 204,
    kIvmdUnknownType = 205,
    kIvmdBadRange = 206,
    kIvmdBadAlignment = 207,
    kIvmdRamOverlap = 208,
    kIvmdKernelOverlap = 209,
    kIvmdOutOfBounds = 210,
    kUnknownIvrsType = 211,
    kIvrsZeroLength = 212,

    // TPM2.
    kTpm2BadLength = 300,
    kTpm2BadStartMethod = 301,
    kTpm2ControlRam = 302,
    kTpm2ControlZero = 303,
    kTpm2ControlOutOfBounds = 304,
    kTpm2LogTruncated = 305,
    kTpm2LogOverflow = 306,
    kTpm2LogRam = 307,
    kTpm2LogOutOfBounds = 308,
    kTpm2LogMisaligned = 309,
    kTpm2LogLamlWithoutLasa = 310,

    // SDEV.
    kSdevEntryTruncated = 400,
    kSdevZeroLength = 401,
    kSdevEntryOverflow = 402,
    kSdevBadType = 403,
    kSdevBadName = 404,
    kSdevBadDevice = 405,
    kSdevBadFunction = 406,
    kSdevBadBus = 407,

    // Memory range rules shared by DMAR RMRR / IVRS IVMD.
    kRangeBad = 500,
    kRangeUnaligned = 501,
    kRangeRamOverlap = 502,
    kRangeKernelOverlap = 503,
    kRangeOutOfBounds = 504
};

struct Issue {
    Severity severity;
    Code code;
    std::string message;
    std::size_t offset = 0;

    bool IsError() const { return severity == Severity::kError; }
    bool IsWarning() const { return severity == Severity::kWarning; }
};

class Report {
public:
    void Error(Code code, std::string message, std::size_t offset = 0) {
        issues_.push_back(Issue{Severity::kError, code, std::move(message), offset});
    }
    void Warn(Code code, std::string message, std::size_t offset = 0) {
        issues_.push_back(Issue{Severity::kWarning, code, std::move(message), offset});
    }

    bool Ok() const {
        for (const Issue& issue : issues_) {
            if (issue.IsError()) {
                return false;
            }
        }
        return true;
    }
    bool HasError() const { return !Ok(); }

    bool Has(Code code) const {
        for (const Issue& issue : issues_) {
            if (issue.code == code) {
                return true;
            }
        }
        return false;
    }
    bool HasError(Code code) const {
        for (const Issue& issue : issues_) {
            if (issue.code == code && issue.IsError()) {
                return true;
            }
        }
        return false;
    }

    const std::vector<Issue>& Issues() const { return issues_; }
    std::size_t ErrorCount() const {
        std::size_t count = 0;
        for (const Issue& issue : issues_) {
            if (issue.IsError()) {
                ++count;
            }
        }
        return count;
    }
    std::size_t WarningCount() const { return issues_.size() - ErrorCount(); }

private:
    std::vector<Issue> issues_;
};

}  // namespace acpivfy
