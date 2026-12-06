#ifndef CTFCHECK_CTF_CHECK_H
#define CTFCHECK_CTF_CHECK_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ctfcheck {

enum class ErrorCode {
    TruncatedInput,
    InvalidMagic,
    UnsupportedVersion,
    HeaderTruncated,
    SectionOrder,
    SectionAlignment,
    SectionOutOfBounds,
    SegmentOverflow,
    InvalidSectionLength,
    TypeHeaderTruncated,
    InvalidTypeKind,
    VlenArithmeticOverflow,
    TypeDataOutOfBounds,
    InvalidTypePadding,
    ResidualBytes,
    TypeIdOutOfRange,
    TypeCycle,
    StringOffsetOutOfRange,
    StringMissingTerminator,
    StringTableMissingTerminator
};

struct Finding {
    ErrorCode code;
    std::uint32_t type_id;
    std::uint64_t offset;
    std::string message;
};

struct Report {
    bool accepted() const noexcept { return findings.empty(); }
    bool has(ErrorCode code) const noexcept;

    std::uint8_t version = 0;
    bool little_endian = true;
    std::uint8_t flags = 0;
    std::uint64_t header_size = 0;
    std::uint64_t type_count = 0;
    std::vector<Finding> findings;
};

const char* error_code_name(ErrorCode code) noexcept;

Report check(const void* data, std::size_t size);
Report check(const std::vector<std::uint8_t>& data);

} // namespace ctfcheck

#endif
