#include "ebpf_verify/result.hpp"

#include <ostream>

namespace ebpf_verify {

namespace {

const char* name_of(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::OK:
            return "OK";
        case ErrorCode::DUPLICATE_MAP_ID:
            return "DUPLICATE_MAP_ID";
        case ErrorCode::UNKNOWN_MAP_ID:
            return "UNKNOWN_MAP_ID";
        case ErrorCode::UNKNOWN_PROGRAM_ID:
            return "UNKNOWN_PROGRAM_ID";
        case ErrorCode::ZERO_MAX_ENTRIES:
            return "ZERO_MAX_ENTRIES";
        case ErrorCode::INVALID_KEY_SIZE:
            return "INVALID_KEY_SIZE";
        case ErrorCode::INVALID_VALUE_SIZE:
            return "INVALID_VALUE_SIZE";
        case ErrorCode::RESERVED_FLAG_SET:
            return "RESERVED_FLAG_SET";
        case ErrorCode::FORBIDDEN_FLAG_FOR_TYPE:
            return "FORBIDDEN_FLAG_FOR_TYPE";
        case ErrorCode::MUTUALLY_EXCLUSIVE_FLAGS:
            return "MUTUALLY_EXCLUSIVE_FLAGS";
        case ErrorCode::READONLY_MAP_WRITE:
            return "READONLY_MAP_WRITE";
        case ErrorCode::RINGBUF_NON_POWER_OF_TWO:
            return "RINGBUF_NON_POWER_OF_TWO";
        case ErrorCode::RINGBUF_NOT_PAGE_ALIGNED:
            return "RINGBUF_NOT_PAGE_ALIGNED";
        case ErrorCode::RINGBUF_INVALID_SIZES:
            return "RINGBUF_INVALID_SIZES";
        case ErrorCode::MULTIPLY_OVERFLOW:
            return "MULTIPLY_OVERFLOW";
        case ErrorCode::MEMORY_QUOTA_EXCEEDED:
            return "MEMORY_QUOTA_EXCEEDED";
        case ErrorCode::LAYOUT_VALUE_SIZE_MISMATCH:
            return "LAYOUT_VALUE_SIZE_MISMATCH";
        case ErrorCode::SPECIAL_FIELD_OUT_OF_BOUNDS:
            return "SPECIAL_FIELD_OUT_OF_BOUNDS";
        case ErrorCode::SPECIAL_FIELD_MISALIGNED:
            return "SPECIAL_FIELD_MISALIGNED";
        case ErrorCode::SPECIAL_FIELDS_OVERLAP:
            return "SPECIAL_FIELDS_OVERLAP";
        case ErrorCode::SPECIAL_FIELD_FORBIDDEN_IN_MAP:
            return "SPECIAL_FIELD_FORBIDDEN_IN_MAP";
        case ErrorCode::ACCESS_ZERO_SIZE:
            return "ACCESS_ZERO_SIZE";
        case ErrorCode::ACCESS_OUT_OF_BOUNDS:
            return "ACCESS_OUT_OF_BOUNDS";
        case ErrorCode::ACCESS_OVERLAPS_SPECIAL_FIELD:
            return "ACCESS_OVERLAPS_SPECIAL_FIELD";
        case ErrorCode::CROSS_TENANT_TAIL_CALL:
            return "CROSS_TENANT_TAIL_CALL";
        case ErrorCode::PRIVILEGE_ESCALATION:
            return "PRIVILEGE_ESCALATION";
        case ErrorCode::TAIL_CALL_INDEX_OUT_OF_BOUNDS:
            return "TAIL_CALL_INDEX_OUT_OF_BOUNDS";
        case ErrorCode::TAIL_CALL_TARGET_NOT_PROG_ARRAY:
            return "TAIL_CALL_TARGET_NOT_PROG_ARRAY";
        case ErrorCode::TAIL_CALL_RECURSION_CYCLE:
            return "TAIL_CALL_RECURSION_CYCLE";
        case ErrorCode::TAIL_CALL_DEPTH_EXCEEDED:
            return "TAIL_CALL_DEPTH_EXCEEDED";
    }
    return "UNKNOWN_ERROR";
}

}  // namespace

const char* error_code_name(ErrorCode code) noexcept { return name_of(code); }

bool ValidationResult::contains(ErrorCode code) const noexcept {
    for (const Issue& issue : issues_) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

std::size_t ValidationResult::count(ErrorCode code) const noexcept {
    std::size_t found = 0;
    for (const Issue& issue : issues_) {
        if (issue.code == code) {
            ++found;
        }
    }
    return found;
}

void ValidationResult::append(const ValidationResult& other) {
    issues_.insert(issues_.end(), other.issues_.begin(), other.issues_.end());
}

std::string ValidationResult::to_string() const {
    std::string text;
    for (const Issue& issue : issues_) {
        text += name_of(issue.code);
        text += ": ";
        text += issue.detail;
        text.push_back('\n');
    }
    return text;
}

std::ostream& operator<<(std::ostream& os, const Issue& issue) {
    os << name_of(issue.code) << " (map=" << issue.map_id
       << ", program=" << issue.program_id << "): " << issue.detail;
    return os;
}

}  // namespace ebpf_verify
