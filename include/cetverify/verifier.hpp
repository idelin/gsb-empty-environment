#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "cetverify/elf_types.hpp"

namespace cet {

enum class IssueCode {
    NotElf64,
    MalformedElf,
    MissingGnuPropertyNote,
    TruncatedNote,
    NoteLengthOverflow,
    NoteMisaligned,
    MissingIbt,
    MissingShstk,
    WritableExecutableSegment,
    TargetNotInExecutableSegment,
    TargetNotEndbr64,
    EndbrInsideInstruction,
    IllegalNotrack,
    IllegalShadowStackWrite,
    DecodeFailure,
};

struct VerifyIssue {
    IssueCode code;
    std::string detail;
    uint64_t address = 0;
};

struct VerifyOptions {
    std::set<uint64_t> indirectTargets;
    bool allowShadowStackWrites = false;
    bool allowWritableExecutable = false;
};

struct VerifyResult {
    bool ok() const noexcept { return issues.empty(); }
    std::vector<VerifyIssue> issues;
};

std::string issueCodeToString(IssueCode code);

VerifyResult verifyCetImage(const Elf64Image& image,
                            const VerifyOptions& options = {});

}  // namespace cet
