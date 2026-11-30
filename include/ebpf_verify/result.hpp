#ifndef EBPF_VERIFY_RESULT_HPP
#define EBPF_VERIFY_RESULT_HPP

#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

#include "ebpf_verify/types.hpp"

namespace ebpf_verify {

enum class ErrorCode : std::uint16_t {
    OK = 0,
    DUPLICATE_MAP_ID,
    UNKNOWN_MAP_ID,
    UNKNOWN_PROGRAM_ID,
    ZERO_MAX_ENTRIES,
    INVALID_KEY_SIZE,
    INVALID_VALUE_SIZE,
    RESERVED_FLAG_SET,
    FORBIDDEN_FLAG_FOR_TYPE,
    MUTUALLY_EXCLUSIVE_FLAGS,
    READONLY_MAP_WRITE,
    RINGBUF_NON_POWER_OF_TWO,
    RINGBUF_NOT_PAGE_ALIGNED,
    RINGBUF_INVALID_SIZES,
    MULTIPLY_OVERFLOW,
    MEMORY_QUOTA_EXCEEDED,
    LAYOUT_VALUE_SIZE_MISMATCH,
    SPECIAL_FIELD_OUT_OF_BOUNDS,
    SPECIAL_FIELD_MISALIGNED,
    SPECIAL_FIELDS_OVERLAP,
    SPECIAL_FIELD_FORBIDDEN_IN_MAP,
    ACCESS_ZERO_SIZE,
    ACCESS_OUT_OF_BOUNDS,
    ACCESS_OVERLAPS_SPECIAL_FIELD,
    CROSS_TENANT_TAIL_CALL,
    PRIVILEGE_ESCALATION,
    TAIL_CALL_INDEX_OUT_OF_BOUNDS,
    TAIL_CALL_TARGET_NOT_PROG_ARRAY,
    TAIL_CALL_RECURSION_CYCLE,
    TAIL_CALL_DEPTH_EXCEEDED,
};

struct Issue {
    ErrorCode code = ErrorCode::OK;
    std::uint32_t map_id = kInvalidId;
    std::uint32_t program_id = kInvalidId;
    std::string detail;
};

class ValidationResult {
public:
    void add(ErrorCode code, std::uint32_t map_id, std::uint32_t program_id,
             std::string detail) {
        issues_.push_back(Issue{code, map_id, program_id, std::move(detail)});
    }

    [[nodiscard]] bool ok() const noexcept { return issues_.empty(); }
    [[nodiscard]] explicit operator bool() const noexcept { return ok(); }
    [[nodiscard]] const std::vector<Issue>& issues() const noexcept {
        return issues_;
    }
    [[nodiscard]] bool contains(ErrorCode code) const noexcept;
    [[nodiscard]] std::size_t count(ErrorCode code) const noexcept;

    void append(const ValidationResult& other);
    [[nodiscard]] std::string to_string() const;

private:
    std::vector<Issue> issues_;
};

const char* error_code_name(ErrorCode code) noexcept;
std::ostream& operator<<(std::ostream& os, const Issue& issue);

}  // namespace ebpf_verify

#endif  // EBPF_VERIFY_RESULT_HPP
