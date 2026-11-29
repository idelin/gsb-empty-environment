#include "ftrace_audit/ftrace_audit.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
using ftrace_audit::AuditError;
using ftrace_audit::AuditPolicy;
using ftrace_audit::AuditResult;
using ftrace_audit::EventTypeRule;

int failures = 0;

#define CHECK(condition)                                                      \
    do {                                                                      \
        if (!(condition)) {                                                   \
            std::cerr << __FILE__ << ':' << __LINE__                          \
                      << ": check failed: " #condition << '\n';               \
            ++failures;                                                       \
        }                                                                     \
    } while (false)

void put_u16(Bytes& data, std::size_t offset, std::uint16_t value) {
    data[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    data[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void put_u32(Bytes& data, std::size_t offset, std::uint32_t value) {
    for (std::size_t index = 0; index < 4U; ++index) {
        data[offset + index] = static_cast<std::uint8_t>(
            (value >> static_cast<std::uint32_t>(index * 8U)) & 0xFFU);
    }
}

void put_u64(Bytes& data, std::size_t offset, std::uint64_t value) {
    for (std::size_t index = 0; index < 8U; ++index) {
        data[offset + index] = static_cast<std::uint8_t>(
            (value >> static_cast<std::uint32_t>(index * 8U)) & 0xFFU);
    }
}

Bytes trace_payload(std::uint16_t type, std::size_t size,
                    std::uint8_t flags = 0, std::uint8_t preempt_count = 0,
                    std::int32_t pid = 42) {
    Bytes payload(size, 0U);
    if (size >= 8U) {
        put_u16(payload, 0U, type);
        payload[2] = flags;
        payload[3] = preempt_count;
        const std::uint32_t raw_pid = static_cast<std::uint32_t>(pid);
        put_u32(payload, 4U, raw_pid);
    }
    return payload;
}

class PageBuilder {
public:
    PageBuilder(std::size_t page_size, std::uint64_t timestamp,
                std::uint64_t commit_flags = 0U)
        : data_(page_size, 0U), commit_flags_(commit_flags) {
        put_u64(data_, 0U, timestamp);
    }

    Bytes& data() noexcept { return data_; }
    const Bytes& data() const noexcept { return data_; }
    std::size_t cursor() const noexcept { return cursor_; }

    void append_inline(std::uint32_t type_len, std::uint32_t delta,
                       const Bytes& payload) {
        CHECK(payload.size() ==
              static_cast<std::size_t>(type_len) * 4U);
        put_u32(data_, cursor_, (delta << 5U) | type_len);
        cursor_ += 4U;
        copy_payload(payload);
        cursor_ += payload.size();
    }

    void append_explicit(std::uint32_t delta, const Bytes& payload) {
        put_u32(data_, cursor_, delta << 5U);
        cursor_ += 4U;
        put_u32(data_, cursor_,
                static_cast<std::uint32_t>(payload.size()) + 4U);
        cursor_ += 4U;
        copy_payload(payload);
        cursor_ += payload.size();
    }

    void append_time_extend(std::uint64_t delta) {
        append_time_control(30U, delta);
    }

    void append_time_stamp(std::uint64_t absolute) {
        append_time_control(31U, absolute);
    }

    void append_terminal_padding() {
        put_u32(data_, cursor_, 29U);
        cursor_ += 4U;
    }

    void append_variable_padding(std::uint32_t padding_length) {
        CHECK(padding_length >= 4U);
        put_u32(data_, cursor_, (1U << 5U) | 29U);
        cursor_ += 4U;
        put_u32(data_, cursor_, padding_length);
        cursor_ += 4U;
        cursor_ += padding_length - 4U;
    }

    void seal() {
        put_u64(data_, 8U,
                commit_flags_ |
                    static_cast<std::uint64_t>(cursor_ - 16U));
    }

    void write_commit_raw(std::uint64_t value) {
        put_u64(data_, 8U, value);
    }

private:
    void copy_payload(const Bytes& payload) {
        for (std::size_t index = 0; index < payload.size(); ++index) {
            data_[cursor_ + index] = payload[index];
        }
    }

    void append_time_control(std::uint32_t type_len, std::uint64_t value) {
        const std::uint32_t low =
            static_cast<std::uint32_t>(value & 0x7FFFFFFULL);
        const std::uint32_t high = static_cast<std::uint32_t>(value >> 27U);
        put_u32(data_, cursor_, (low << 5U) | type_len);
        cursor_ += 4U;
        put_u32(data_, cursor_, high);
        cursor_ += 4U;
    }

    Bytes data_;
    std::uint64_t commit_flags_;
    std::size_t cursor_ = 16U;
};

AuditPolicy make_policy(const EventTypeRule* rules, std::size_t count) {
    AuditPolicy policy;
    policy.event_types = rules;
    policy.event_type_count = count;
    return policy;
}

void expect_error(const AuditResult& result, AuditError expected,
                  const char* scenario) {
    if (result.accepted()) {
        std::cerr << scenario << ": expected failure, audit was accepted\n";
        ++failures;
        return;
    }
    const AuditError actual = result.findings.front().error;
    if (actual != expected) {
        std::cerr << scenario << ": expected "
                  << ftrace_audit::audit_error_name(expected) << ", got "
                  << ftrace_audit::audit_error_name(actual) << '\n';
        ++failures;
    }
}

const EventTypeRule kRules[] = {
    {10U, 12U},
    {11U, 16U},
    {12U, 8U},
};
const AuditPolicy kPolicy =
    make_policy(kRules, sizeof(kRules) / sizeof(kRules[0]));

void test_valid_multipage_stream() {
    PageBuilder page0(4096U, 1000U);
    page0.append_inline(3U, 10U, trace_payload(10U, 12U));
    page0.append_time_extend((1ULL << 27U) + 100U);
    page0.append_explicit(3U, trace_payload(11U, 16U));
    page0.append_time_stamp(134219000U);
    page0.append_inline(2U, 0U, trace_payload(12U, 8U));
    page0.append_variable_padding(8U);
    page0.seal();

    PageBuilder page1(4096U, 134319000U,
                      ftrace_audit::kRbMissedEvents |
                          ftrace_audit::kRbMissedStored);
    page1.append_inline(3U, 5U, trace_payload(10U, 12U));
    page1.append_terminal_padding();
    page1.seal();

    PageBuilder page2(4096U, 134319005U,
                      ftrace_audit::kRbMissedEvents);
    page2.seal();

    Bytes stream = page0.data();
    stream.insert(stream.end(), page1.data().begin(), page1.data().end());
    stream.insert(stream.end(), page2.data().begin(), page2.data().end());

    const AuditResult result =
        ftrace_audit::audit_ring_buffer_pages(stream, 4096U, kPolicy);
    CHECK(result.accepted());
    if (!result.accepted()) {
        std::cerr << "valid stream rejected: "
                  << ftrace_audit::audit_error_name(
                         result.findings.front().error)
                  << " page " << result.findings.front().page_index
                  << " offset " << result.findings.front().page_offset << ": "
                  << result.findings.front().detail << '\n';
    }
    CHECK(result.pages.size() == 3U);
    CHECK(result.events.size() == 4U);
    if (result.pages.size() == 3U) {
        CHECK(result.pages[0].data_event_count == 3U);
        CHECK(result.pages[0].padding_count == 1U);
        CHECK(result.pages[1].missed_events);
        CHECK(result.pages[1].missed_stored);
        CHECK(result.pages[1].data_event_count == 1U);
        CHECK(result.pages[2].commit_length == 0U);
        CHECK(result.pages[2].missed_events);
        CHECK(!result.pages[2].missed_stored);
    }
    if (result.events.size() == 4U) {
        CHECK(result.events[0].timestamp == 1010U);
        CHECK(result.events[1].timestamp == 134218841U);
        CHECK(result.events[2].timestamp == 134219000U);
        CHECK(result.events[3].timestamp == 134319005U);
        CHECK(result.events[1].payload_size == 16U);
        CHECK(result.events[0].pid == 42);
    }
}

void test_commit_validation() {
    {
        PageBuilder page(4096U, 100U);
        page.write_commit_raw((1ULL << 32U) | 4U);
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kCommitHighBits, "commit high bits");
    }
    {
        PageBuilder page(4096U, 100U);
        page.write_commit_raw(ftrace_audit::kRbMissedStored | 4U);
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kInvalidCommitFlags,
                     "stored without missed events");
    }
    {
        PageBuilder page(4096U, 100U);
        page.write_commit_raw(3U);
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kCommitLengthUnaligned,
                     "unaligned commit length");
    }
    {
        PageBuilder page(4096U, 100U);
        page.write_commit_raw(4096U - 12U);
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kCommitLengthOutOfRange,
                     "commit length out of range");
    }
}

void test_high_time_stamp_components() {
    const std::uint64_t absolute = (1ULL << 40U) + 500U;
    PageBuilder page(4096U, 1000U);
    page.append_time_stamp(absolute);
    page.append_inline(2U, 0U, trace_payload(12U, 8U));
    page.seal();

    const AuditResult result =
        ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
    CHECK(result.accepted());
    CHECK(result.events.size() == 1U);
    if (result.events.size() == 1U) {
        CHECK(result.events[0].timestamp == absolute);
    }
}

void test_hidden_page_tail() {
    PageBuilder page(4096U, 100U);
    page.seal();
    page.data()[100U] = 0xA5U;
    const AuditResult strict =
        ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
    expect_error(strict, AuditError::kPageTailSmuggling,
                 "nonzero page tail");

    AuditPolicy permissive = kPolicy;
    permissive.reject_nonzero_page_tail = false;
    const AuditResult relaxed =
        ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, permissive);
    CHECK(relaxed.accepted());
}

void test_padding_smuggling() {
    {
        PageBuilder page(4096U, 100U);
        page.append_variable_padding(8U);
        page.seal();
        page.data()[page.cursor() - 1U] = 0x7EU;
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kPaddingSmuggling,
                     "variable padding smuggling");
    }
    {
        PageBuilder page(4096U, 100U);
        page.append_terminal_padding();
        page.write_commit_raw(12U);
        page.data()[24U] = 0x33U;
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kPaddingSmuggling,
                     "terminal padding smuggling");
    }
}

void test_time_control_errors() {
    {
        PageBuilder page(4096U, 1000U);
        page.append_time_extend(1U);
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kOrphanTimeExtend,
                     "orphan time extend");
    }
    {
        PageBuilder page(4096U, 1000U);
        page.append_time_extend(1U);
        page.append_time_extend(2U);
        page.append_inline(2U, 0U, trace_payload(12U, 8U));
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kConsecutiveTimeExtend,
                     "double time extend");
    }
    {
        PageBuilder page(4096U, 1000U);
        page.append_time_extend(1U);
        page.append_terminal_padding();
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kTimeEventNotFollowedByData,
                     "time extend before padding");
    }
    {
        PageBuilder page(4096U, 1000U);
        page.append_time_stamp(1000U);
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kOrphanTimeStamp,
                     "orphan time stamp");
    }
    {
        PageBuilder page(4096U, 1000U);
        page.append_time_stamp(1000U);
        page.append_terminal_padding();
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kTimeEventNotFollowedByData,
                     "time stamp before padding");
    }
}

void test_timestamp_errors() {
    {
        PageBuilder page(4096U, 1000U);
        page.append_time_stamp(999U);
        page.append_inline(2U, 0U, trace_payload(12U, 8U));
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kTimestampRegression,
                     "time stamp regression");
    }
    {
        PageBuilder page0(4096U, 5000U);
        page0.seal();
        PageBuilder page1(4096U, 4999U);
        page1.seal();
        Bytes stream = page0.data();
        stream.insert(stream.end(), page1.data().begin(), page1.data().end());
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(stream, 4096U, kPolicy);
        expect_error(result, AuditError::kTimestampRegression,
                     "cross-page header regression");
    }
    {
        AuditPolicy policy = kPolicy;
        policy.max_clock_jump_ns = 100U;
        PageBuilder page(4096U, 1000U);
        page.append_inline(2U, 101U, trace_payload(12U, 8U));
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, policy);
        expect_error(result, AuditError::kClockJumpTooLarge,
                     "event clock jump");
    }
    {
        AuditPolicy policy = kPolicy;
        policy.max_clock_jump_ns = 100U;
        PageBuilder page0(4096U, 1000U);
        page0.seal();
        PageBuilder page1(4096U, 1101U);
        page1.seal();
        Bytes stream = page0.data();
        stream.insert(stream.end(), page1.data().begin(), page1.data().end());
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(stream, 4096U, policy);
        expect_error(result, AuditError::kClockJumpTooLarge,
                     "page header clock jump");
    }
    {
        AuditPolicy policy = kPolicy;
        policy.max_clock_jump_ns = 100U;
        PageBuilder page(4096U, 1000U);
        page.append_time_stamp(1101U);
        page.append_inline(2U, 0U, trace_payload(12U, 8U));
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, policy);
        expect_error(result, AuditError::kClockJumpTooLarge,
                     "time stamp clock jump");
    }
    {
        AuditPolicy policy = kPolicy;
        policy.max_clock_jump_ns = 100U;
        PageBuilder page(4096U, 1000U);
        page.append_time_extend(101U);
        page.append_inline(2U, 0U, trace_payload(12U, 8U));
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, policy);
        expect_error(result, AuditError::kClockJumpTooLarge,
                     "time extend clock jump");
    }
    {
        PageBuilder page(4096U,
                         std::numeric_limits<std::uint64_t>::max());
        page.append_inline(2U, 1U, trace_payload(12U, 8U));
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kTimestampOverflow,
                     "timestamp overflow");
    }
}

void test_event_length_errors() {
    {
        PageBuilder page(4096U, 1000U);
        put_u32(page.data(), page.cursor(), 0U);
        put_u32(page.data(), page.cursor() + 4U, 0xFFFFFFFCU);
        page.write_commit_raw(8U);
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kExplicitLengthOverflow,
                     "explicit length wrap");
    }
    {
        PageBuilder page(4096U, 1000U);
        put_u32(page.data(), page.cursor(), 0U);
        put_u32(page.data(), page.cursor() + 4U, 0U);
        page.write_commit_raw(8U);
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kInvalidEventLength,
                     "explicit length below four");
    }
    {
        PageBuilder page(4096U, 1000U);
        put_u32(page.data(), page.cursor(), 4U);
        page.write_commit_raw(8U);
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kTruncatedEvent,
                     "truncated inline event");
    }
}

void test_trace_entry_errors() {
    {
        PageBuilder page(4096U, 1000U);
        page.append_inline(2U, 0U, trace_payload(999U, 8U));
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kUnknownEventType,
                     "unknown event type");
    }
    {
        PageBuilder page(4096U, 1000U);
        page.append_inline(1U, 0U, trace_payload(10U, 4U));
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kTruncatedTraceEntry,
                     "truncated trace entry");
    }
    {
        PageBuilder page(4096U, 1000U);
        page.append_inline(2U, 0U, trace_payload(10U, 8U));
        page.seal();
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(page.data(), 4096U, kPolicy);
        expect_error(result, AuditError::kPayloadTooSmall,
                     "event below declared size");
    }
}

void test_argument_validation() {
    {
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(nullptr, 16U, 4096U, kPolicy);
        expect_error(result, AuditError::kInvalidArgument, "null input");
    }
    {
        Bytes bytes(4096U, 0U);
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(bytes, 3000U, kPolicy);
        expect_error(result, AuditError::kInvalidPageSize, "invalid page size");
    }
    {
        Bytes bytes(4100U, 0U);
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(bytes, 4096U, kPolicy);
        expect_error(result, AuditError::kInvalidInputSize,
                     "partial page input");
    }
    {
        AuditPolicy policy;
        policy.event_types = nullptr;
        policy.event_type_count = 1U;
        Bytes bytes(4096U, 0U);
        const AuditResult result =
            ftrace_audit::audit_ring_buffer_pages(bytes, 4096U, policy);
        expect_error(result, AuditError::kInvalidPolicy,
                     "invalid whitelist pointer");
    }
}

}  // namespace

int main() {
    test_valid_multipage_stream();
    test_commit_validation();
    test_high_time_stamp_components();
    test_hidden_page_tail();
    test_padding_smuggling();
    test_time_control_errors();
    test_timestamp_errors();
    test_event_length_errors();
    test_trace_entry_errors();
    test_argument_validation();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all ftrace audit tests passed\n";
    return 0;
}
