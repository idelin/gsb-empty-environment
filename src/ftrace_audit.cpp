#include "ftrace_audit/ftrace_audit.h"

#include <cstring>
#include <string>
#include <utility>

namespace ftrace_audit {
namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

inline u16 read_u16_le(const u8* data) noexcept {
    return static_cast<u16>(static_cast<u16>(data[0]) |
                            static_cast<u16>(static_cast<u16>(data[1]) << 8U));
}

inline u32 read_u32_le(const u8* data) noexcept {
    return static_cast<u32>(data[0]) |
           (static_cast<u32>(data[1]) << 8U) |
           (static_cast<u32>(data[2]) << 16U) |
           (static_cast<u32>(data[3]) << 24U);
}

inline u64 read_u64_le(const u8* data) noexcept {
    return static_cast<u64>(read_u32_le(data)) |
           (static_cast<u64>(read_u32_le(data + 4U)) << 32U);
}

inline std::int32_t read_i32_le(const u8* data) noexcept {
    const u32 raw = read_u32_le(data);
    std::int32_t value = 0;
    static_assert(sizeof(value) == sizeof(raw), "unexpected int32_t size");
    std::memcpy(&value, &raw, sizeof(value));
    return value;
}

std::size_t first_nonzero(const u8* data, std::size_t begin,
                          std::size_t end) noexcept {
    for (std::size_t index = begin; index < end; ++index) {
        if (data[index] != 0U) {
            return index;
        }
    }
    return end;
}

enum class PendingTimeEvent {
    kNone,
    kExtend,
    kStamp,
};

class Auditor {
public:
    Auditor(const u8* data, std::size_t size, std::size_t page_size,
            const AuditPolicy& policy)
        : data_(data), size_(size), page_size_(page_size), policy_(policy) {}

    AuditResult run() {
        if (!validate_input()) {
            return std::move(result_);
        }

        const std::size_t page_count = size_ / page_size_;
        for (std::size_t page_index = 0; page_index < page_count;
             ++page_index) {
            if (!audit_page(page_index)) {
                break;
            }
        }
        return std::move(result_);
    }

private:
    bool validate_input() {
        if (data_ == nullptr && size_ != 0U) {
            return fail(AuditError::kInvalidArgument, 0U, 0U,
                        "non-null page data is required");
        }
        if (page_size_ < kMinimumPageSize ||
            page_size_ > kMaximumPageSize ||
            (page_size_ & (page_size_ - 1U)) != 0U) {
            return fail(AuditError::kInvalidPageSize, 0U, 0U,
                        "page_size must be a power of two from 4096 to 65536");
        }
        if (size_ == 0U || size_ % page_size_ != 0U) {
            return fail(AuditError::kInvalidInputSize, 0U, 0U,
                        "input must contain one or more complete pages");
        }
        if (policy_.event_type_count != 0U &&
            policy_.event_types == nullptr) {
            return fail(AuditError::kInvalidPolicy, 0U, 0U,
                        "event type whitelist pointer is null");
        }
        return true;
    }

    bool audit_page(std::size_t page_index) {
        const std::size_t page_base = page_index * page_size_;
        const u8* page_data = data_ + page_base;

        PageAudit page;
        page.header_timestamp = read_u64_le(page_data);
        page.commit_raw = read_u64_le(page_data + 8U);
        result_.pages.push_back(page);
        PageAudit& page_report = result_.pages.back();

        if (!have_clock_) {
            clock_ = page_report.header_timestamp;
            have_clock_ = true;
        } else {
            if (page_report.header_timestamp < clock_) {
                return fail(AuditError::kTimestampRegression, page_index, 0U,
                             "page header timestamp regressed from " +
                                 std::to_string(clock_) + " to " +
                                 std::to_string(page_report.header_timestamp));
            }
            const u64 jump = page_report.header_timestamp - clock_;
            if (jump > policy_.max_clock_jump_ns) {
                return fail(AuditError::kClockJumpTooLarge, page_index, 0U,
                             "page header clock jump exceeds policy: " +
                                 std::to_string(jump));
            }
            clock_ = page_report.header_timestamp;
        }

        const u64 raw_commit = page_report.commit_raw;
        if ((raw_commit >> 32U) != 0U) {
            return fail(AuditError::kCommitHighBits, page_index, 8U,
                        "reserved high 32 commit bits are nonzero");
        }

        page_report.missed_events = (raw_commit & kRbMissedEvents) != 0U;
        page_report.missed_stored = (raw_commit & kRbMissedStored) != 0U;
        if (page_report.missed_stored && !page_report.missed_events) {
            return fail(AuditError::kInvalidCommitFlags, page_index, 8U,
                        "RB_MISSED_STORED requires RB_MISSED_EVENTS");
        }

        const u32 commit_length =
            static_cast<u32>(raw_commit & kCommitLengthMask);
        page_report.commit_length = commit_length;
        if ((commit_length & 3U) != 0U) {
            return fail(AuditError::kCommitLengthUnaligned, page_index, 8U,
                        "commit length is not four-byte aligned");
        }

        const std::size_t maximum_commit = page_size_ - kPageHeaderSize;
        if (static_cast<std::size_t>(commit_length) > maximum_commit) {
            return fail(AuditError::kCommitLengthOutOfRange, page_index, 8U,
                        "commit length exceeds the page data area");
        }

        const std::size_t commit_end =
            kPageHeaderSize + static_cast<std::size_t>(commit_length);
        if (policy_.reject_nonzero_page_tail) {
            const std::size_t hidden = first_nonzero(
                page_data, commit_end, page_size_);
            if (hidden != page_size_) {
                return fail(AuditError::kPageTailSmuggling, page_index, hidden,
                            "nonzero byte in the uncommitted page tail");
            }
        }

        if (!audit_event_stream(page_index, page_data, commit_end,
                                page_report)) {
            return false;
        }

        if (pending_time_ == PendingTimeEvent::kExtend) {
            return fail(AuditError::kOrphanTimeExtend, page_index, commit_end,
                        "TIME_EXTEND at page end has no following data event");
        }
        if (pending_time_ == PendingTimeEvent::kStamp) {
            return fail(AuditError::kOrphanTimeStamp, page_index, commit_end,
                        "TIME_STAMP at page end has no following data event");
        }

        page_report.last_timestamp = clock_;
        return true;
    }

    bool audit_event_stream(std::size_t page_index, const u8* page_data,
                            std::size_t commit_end, PageAudit& page_report) {
        std::size_t offset = kPageHeaderSize;
        while (offset < commit_end) {
            const std::size_t remaining = commit_end - offset;
            if (remaining < 4U) {
                return fail(AuditError::kTruncatedEvent, page_index, offset,
                            "truncated ring_buffer_event header");
            }

            const u32 header = read_u32_le(page_data + offset);
            const u32 type_len = header & 0x1FU;
            const u32 time_delta = header >> 5U;

            if (pending_time_ != PendingTimeEvent::kNone &&
                type_len >= 29U) {
                if (pending_time_ == PendingTimeEvent::kExtend &&
                    type_len == 30U) {
                    return fail(AuditError::kConsecutiveTimeExtend, page_index,
                                offset, "consecutive TIME_EXTEND events");
                }
                return fail(AuditError::kTimeEventNotFollowedByData, page_index,
                            offset,
                            "time-control event must be followed by data");
            }

            if (type_len == 29U) {
                if (!audit_padding(page_index, page_data, offset, commit_end,
                                   time_delta)) {
                    return false;
                }
                if (time_delta == 0U) {
                    offset = commit_end;
                } else {
                    const u32 padding_length =
                        read_u32_le(page_data + offset + 4U);
                    offset += 4U + static_cast<std::size_t>(padding_length);
                }
                ++page_report.event_count;
                ++page_report.padding_count;
                continue;
            }

            if (type_len == 30U) {
                if (remaining < 8U) {
                    return fail(AuditError::kTruncatedEvent, page_index, offset,
                                "truncated TIME_EXTEND event");
                }
                const u32 upper = read_u32_le(page_data + offset + 4U);
                const u64 delta = static_cast<u64>(time_delta) |
                                  (static_cast<u64>(upper) << 27U);
                if (!advance_clock(page_index, offset, delta,
                                   "TIME_EXTEND delta")) {
                    return false;
                }
                pending_time_ = PendingTimeEvent::kExtend;
                offset += 8U;
                ++page_report.event_count;
                continue;
            }

            if (type_len == 31U) {
                if (remaining < 8U) {
                    return fail(AuditError::kTruncatedEvent, page_index, offset,
                                "truncated TIME_STAMP event");
                }
                const u32 upper = read_u32_le(page_data + offset + 4U);
                const u64 absolute = static_cast<u64>(time_delta) |
                                     (static_cast<u64>(upper) << 27U);
                if (!reset_clock(page_index, offset, absolute)) {
                    return false;
                }
                pending_time_ = PendingTimeEvent::kStamp;
                offset += 8U;
                ++page_report.event_count;
                continue;
            }

            std::size_t payload_size = 0U;
            std::size_t payload_offset = 0U;
            std::size_t event_size = 0U;
            if (type_len == 0U) {
                if (remaining < 8U) {
                    return fail(AuditError::kTruncatedEvent, page_index, offset,
                                "truncated explicit-length event");
                }
                const u32 explicit_length =
                    read_u32_le(page_data + offset + 4U);
                if (explicit_length < 4U) {
                    return fail(AuditError::kInvalidEventLength, page_index,
                                offset, "explicit event length is below four");
                }
                if ((explicit_length & 3U) != 0U) {
                    return fail(AuditError::kInvalidEventLength, page_index,
                                offset,
                                "explicit event length is not four-byte aligned");
                }
                if (static_cast<std::size_t>(explicit_length) >
                    remaining - 4U) {
                    return fail(
                        AuditError::kExplicitLengthOverflow, page_index, offset,
                        "array[0] length overflows the committed event area");
                }
                payload_size =
                    static_cast<std::size_t>(explicit_length) - 4U;
                payload_offset = offset + 8U;
                event_size = 4U + static_cast<std::size_t>(explicit_length);
            } else {
                payload_size = static_cast<std::size_t>(type_len) * 4U;
                payload_offset = offset + 4U;
                event_size = 4U + payload_size;
                if (event_size > remaining) {
                    return fail(AuditError::kTruncatedEvent, page_index, offset,
                                "inline event payload exceeds commit length");
                }
            }

            if (!audit_data_event(page_index, page_data, offset,
                                  payload_offset, payload_size, event_size,
                                  time_delta, page_report)) {
                return false;
            }
            pending_time_ = PendingTimeEvent::kNone;
            offset += event_size;
        }
        return true;
    }

    bool audit_padding(std::size_t page_index, const u8* page_data,
                       std::size_t offset, std::size_t commit_end,
                       u32 time_delta) {
        if (time_delta == 0U) {
            const std::size_t hidden =
                first_nonzero(page_data, offset + 4U, commit_end);
            if (hidden != commit_end) {
                return fail(AuditError::kPaddingSmuggling, page_index, hidden,
                            "nonzero byte inside terminal padding");
            }
            return true;
        }

        const std::size_t remaining = commit_end - offset;
        if (remaining < 8U) {
            return fail(AuditError::kTruncatedEvent, page_index, offset,
                        "truncated variable-length PADDING event");
        }
        const u32 padding_length = read_u32_le(page_data + offset + 4U);
        if ((padding_length & 3U) != 0U ||
            static_cast<std::size_t>(padding_length) > remaining - 4U) {
            return fail(AuditError::kInvalidPaddingLength, page_index, offset,
                        "PADDING array[0] length is invalid");
        }

        const std::size_t padding_end =
            offset + 4U + static_cast<std::size_t>(padding_length);
        const std::size_t hidden =
            first_nonzero(page_data, offset + 8U, padding_end);
        if (hidden != padding_end) {
            return fail(AuditError::kPaddingSmuggling, page_index, hidden,
                        "nonzero byte inside variable-length PADDING");
        }
        return true;
    }

    bool audit_data_event(std::size_t page_index, const u8* page_data,
                          std::size_t offset, std::size_t payload_offset,
                          std::size_t payload_size, std::size_t event_size,
                          u32 time_delta, PageAudit& page_report) {
        if (payload_size < 8U) {
            return fail(AuditError::kTruncatedTraceEntry, page_index, offset,
                        "data payload is smaller than trace_entry");
        }

        const u8* payload = page_data + payload_offset;
        const u16 type = read_u16_le(payload);
        const u8 flags = payload[2];
        const u8 preempt_count = payload[3];
        const std::int32_t pid = read_i32_le(payload + 4U);

        const EventTypeRule* rule = find_event_rule(type);
        if (rule == nullptr) {
            return fail(AuditError::kUnknownEventType, page_index, offset,
                        "trace_entry type " + std::to_string(type) +
                            " is not whitelisted");
        }
        if (payload_size <
            static_cast<std::size_t>(rule->minimum_payload_size)) {
            return fail(AuditError::kPayloadTooSmall, page_index, offset,
                        "trace_entry type " + std::to_string(type) +
                            " payload is smaller than its declared size");
        }

        if (!advance_clock(page_index, offset, static_cast<u64>(time_delta),
                           "event time_delta")) {
            return false;
        }

        EventAudit event;
        event.page_index = page_index;
        event.page_offset = offset;
        event.event_size = event_size;
        event.payload_size = payload_size;
        event.timestamp = clock_;
        event.type = type;
        event.flags = flags;
        event.preempt_count = preempt_count;
        event.pid = pid;
        result_.events.push_back(event);

        ++page_report.event_count;
        ++page_report.data_event_count;
        return true;
    }

    const EventTypeRule* find_event_rule(u16 type) const noexcept {
        for (std::size_t index = 0; index < policy_.event_type_count;
             ++index) {
            if (policy_.event_types[index].type == type) {
                return &policy_.event_types[index];
            }
        }
        return nullptr;
    }

    bool advance_clock(std::size_t page_index, std::size_t offset,
                       u64 delta, const char* what) {
        if (delta > std::numeric_limits<u64>::max() - clock_) {
            return fail(AuditError::kTimestampOverflow, page_index, offset,
                        std::string(what) + " overflows the 64-bit clock");
        }
        if (delta > policy_.max_clock_jump_ns) {
            return fail(AuditError::kClockJumpTooLarge, page_index, offset,
                        std::string(what) + " exceeds policy: " +
                            std::to_string(delta));
        }
        clock_ += delta;
        return true;
    }

    bool reset_clock(std::size_t page_index, std::size_t offset,
                     u64 absolute) {
        if (absolute < clock_) {
            return fail(AuditError::kTimestampRegression, page_index, offset,
                        "TIME_STAMP regressed from " + std::to_string(clock_) +
                            " to " + std::to_string(absolute));
        }
        const u64 jump = absolute - clock_;
        if (jump > policy_.max_clock_jump_ns) {
            return fail(AuditError::kClockJumpTooLarge, page_index, offset,
                        "TIME_STAMP clock jump exceeds policy: " +
                            std::to_string(jump));
        }
        clock_ = absolute;
        return true;
    }

    bool fail(AuditError error, std::size_t page_index, std::size_t page_offset,
              std::string detail) {
        Finding finding;
        finding.error = error;
        finding.page_index = page_index;
        finding.page_offset = page_offset;
        finding.global_offset = page_index * page_size_ + page_offset;
        finding.detail = std::move(detail);
        result_.findings.push_back(std::move(finding));
        return false;
    }

    const u8* data_;
    std::size_t size_;
    std::size_t page_size_;
    const AuditPolicy& policy_;
    AuditResult result_;
    u64 clock_ = 0;
    bool have_clock_ = false;
    PendingTimeEvent pending_time_ = PendingTimeEvent::kNone;
};

}  // namespace

const char* audit_error_name(AuditError error) noexcept {
    switch (error) {
        case AuditError::kNone:
            return "NONE";
        case AuditError::kInvalidArgument:
            return "INVALID_ARGUMENT";
        case AuditError::kInvalidPageSize:
            return "INVALID_PAGE_SIZE";
        case AuditError::kInvalidInputSize:
            return "INVALID_INPUT_SIZE";
        case AuditError::kInvalidPolicy:
            return "INVALID_POLICY";
        case AuditError::kCommitHighBits:
            return "COMMIT_HIGH_BITS";
        case AuditError::kInvalidCommitFlags:
            return "INVALID_COMMIT_FLAGS";
        case AuditError::kCommitLengthUnaligned:
            return "COMMIT_LENGTH_UNALIGNED";
        case AuditError::kCommitLengthOutOfRange:
            return "COMMIT_LENGTH_OUT_OF_RANGE";
        case AuditError::kPageTailSmuggling:
            return "PAGE_TAIL_SMUGGLING";
        case AuditError::kTruncatedEvent:
            return "TRUNCATED_EVENT";
        case AuditError::kInvalidEventLength:
            return "INVALID_EVENT_LENGTH";
        case AuditError::kExplicitLengthOverflow:
            return "EXPLICIT_LENGTH_OVERFLOW";
        case AuditError::kInvalidPaddingLength:
            return "INVALID_PADDING_LENGTH";
        case AuditError::kPaddingSmuggling:
            return "PADDING_SMUGGLING";
        case AuditError::kConsecutiveTimeExtend:
            return "CONSECUTIVE_TIME_EXTEND";
        case AuditError::kOrphanTimeExtend:
            return "ORPHAN_TIME_EXTEND";
        case AuditError::kOrphanTimeStamp:
            return "ORPHAN_TIME_STAMP";
        case AuditError::kTimeEventNotFollowedByData:
            return "TIME_EVENT_NOT_FOLLOWED_BY_DATA";
        case AuditError::kTimestampRegression:
            return "TIMESTAMP_REGRESSION";
        case AuditError::kTimestampOverflow:
            return "TIMESTAMP_OVERFLOW";
        case AuditError::kClockJumpTooLarge:
            return "CLOCK_JUMP_TOO_LARGE";
        case AuditError::kTruncatedTraceEntry:
            return "TRUNCATED_TRACE_ENTRY";
        case AuditError::kUnknownEventType:
            return "UNKNOWN_EVENT_TYPE";
        case AuditError::kPayloadTooSmall:
            return "PAYLOAD_TOO_SMALL";
    }
    return "UNKNOWN_ERROR";
}

AuditResult audit_ring_buffer_pages(const u8* data, std::size_t size,
                                    std::size_t page_size,
                                    const AuditPolicy& policy) {
    Auditor auditor(data, size, page_size, policy);
    return auditor.run();
}

AuditResult audit_ring_buffer_pages(const std::vector<u8>& data,
                                    std::size_t page_size,
                                    const AuditPolicy& policy) {
    return audit_ring_buffer_pages(data.data(), data.size(), page_size,
                                   policy);
}

}  // namespace ftrace_audit
