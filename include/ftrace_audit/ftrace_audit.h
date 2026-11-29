#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace ftrace_audit {

inline constexpr std::uint64_t kCommitLengthMask = 0x3FFFFFFFULL;
inline constexpr std::uint64_t kRbMissedEvents = 1ULL << 31U;
inline constexpr std::uint64_t kRbMissedStored = 1ULL << 30U;
inline constexpr std::size_t kPageHeaderSize = 16U;
inline constexpr std::size_t kMinimumPageSize = 4096U;
inline constexpr std::size_t kMaximumPageSize = 65536U;

enum class AuditError : std::uint32_t {
    kNone = 0,
    kInvalidArgument,
    kInvalidPageSize,
    kInvalidInputSize,
    kInvalidPolicy,
    kCommitHighBits,
    kInvalidCommitFlags,
    kCommitLengthUnaligned,
    kCommitLengthOutOfRange,
    kPageTailSmuggling,
    kTruncatedEvent,
    kInvalidEventLength,
    kExplicitLengthOverflow,
    kInvalidPaddingLength,
    kPaddingSmuggling,
    kConsecutiveTimeExtend,
    kOrphanTimeExtend,
    kOrphanTimeStamp,
    kTimeEventNotFollowedByData,
    kTimestampRegression,
    kTimestampOverflow,
    kClockJumpTooLarge,
    kTruncatedTraceEntry,
    kUnknownEventType,
    kPayloadTooSmall,
};

const char* audit_error_name(AuditError error) noexcept;

struct EventTypeRule {
    std::uint16_t type = 0;
    // Minimum payload bytes, including the eight-byte trace_entry header.
    std::uint32_t minimum_payload_size = 8;
};

struct AuditPolicy {
    // An empty whitelist is default-deny for data events.
    const EventTypeRule* event_types = nullptr;
    std::size_t event_type_count = 0;
    bool reject_nonzero_page_tail = true;
    std::uint64_t max_clock_jump_ns =
        std::numeric_limits<std::uint64_t>::max();
};

struct Finding {
    AuditError error = AuditError::kNone;
    std::size_t page_index = 0;
    std::size_t page_offset = 0;
    std::size_t global_offset = 0;
    std::string detail;
};

struct PageAudit {
    std::uint64_t header_timestamp = 0;
    std::uint64_t commit_raw = 0;
    std::uint32_t commit_length = 0;
    bool missed_events = false;
    bool missed_stored = false;
    std::size_t event_count = 0;
    std::size_t data_event_count = 0;
    std::size_t padding_count = 0;
    std::uint64_t last_timestamp = 0;
};

struct EventAudit {
    std::size_t page_index = 0;
    std::size_t page_offset = 0;
    std::size_t event_size = 0;
    std::size_t payload_size = 0;
    std::uint64_t timestamp = 0;
    std::uint16_t type = 0;
    std::uint8_t flags = 0;
    std::uint8_t preempt_count = 0;
    std::int32_t pid = 0;
};

struct AuditResult {
    std::vector<PageAudit> pages;
    std::vector<EventAudit> events;
    std::vector<Finding> findings;

    bool accepted() const noexcept { return findings.empty(); }

    const Finding* first_error() const noexcept {
        return findings.empty() ? nullptr : &findings.front();
    }
};

AuditResult audit_ring_buffer_pages(
    const std::uint8_t* data,
    std::size_t size,
    std::size_t page_size,
    const AuditPolicy& policy = AuditPolicy{});

AuditResult audit_ring_buffer_pages(
    const std::vector<std::uint8_t>& data,
    std::size_t page_size,
    const AuditPolicy& policy = AuditPolicy{});

}  // namespace ftrace_audit
