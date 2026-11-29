#include "perf_data_audit.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

using perf_audit::AuditReport;
using perf_audit::ErrorCode;
using perf_audit::EventRecord;

int g_failures = 0;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,     \
                         #condition);                                        \
            ++g_failures;                                                    \
        }                                                                    \
    } while (false)

void put_u16(std::vector<uint8_t>& bytes, std::size_t offset, uint16_t value) {
    bytes[offset] = static_cast<uint8_t>(value & 0xFFU);
    bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
}

void put_u32(std::vector<uint8_t>& bytes, std::size_t offset, uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        bytes[offset + i] =
            static_cast<uint8_t>((value >> (i * 8U)) & 0xFFU);
    }
}

void put_u64(std::vector<uint8_t>& bytes, std::size_t offset, uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        bytes[offset + i] =
            static_cast<uint8_t>((value >> (i * 8U)) & 0xFFU);
    }
}

void append_u16(std::vector<uint8_t>& bytes, uint16_t value) {
    bytes.push_back(static_cast<uint8_t>(value & 0xFFU));
    bytes.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
}

void append_u32(std::vector<uint8_t>& bytes, uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        bytes.push_back(static_cast<uint8_t>((value >> (i * 8U)) & 0xFFU));
    }
}

void append_u64(std::vector<uint8_t>& bytes, uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        bytes.push_back(static_cast<uint8_t>((value >> (i * 8U)) & 0xFFU));
    }
}

void append_cstr(std::vector<uint8_t>& bytes, const std::string& value) {
    bytes.insert(bytes.end(), value.begin(), value.end());
    bytes.push_back(0);
}

std::vector<uint8_t> sample_id_tail(uint32_t pid, uint32_t tid, uint64_t time,
                                    uint64_t id) {
    std::vector<uint8_t> tail;
    append_u32(tail, pid);
    append_u32(tail, tid);
    append_u64(tail, time);
    append_u64(tail, id);
    return tail;
}

struct AppendedEvent {
    std::size_t offset = 0;
    std::size_t body_size = 0;
};

AppendedEvent append_event(std::vector<uint8_t>& out, uint32_t type,
                           std::vector<uint8_t> body,
                           const std::vector<uint8_t>& tail) {
    const std::size_t unpadded = 8U + body.size() + tail.size();
    const std::size_t padding = (8U - (unpadded % 8U)) % 8U;
    body.resize(body.size() + padding, 0);
    const std::size_t total = 8U + body.size() + tail.size();
    const std::size_t offset = out.size();
    append_u32(out, type);
    append_u16(out, 0);
    append_u16(out, static_cast<uint16_t>(total));
    out.insert(out.end(), body.begin(), body.end());
    out.insert(out.end(), tail.begin(), tail.end());
    return AppendedEvent{offset, body.size()};
}

struct BuildConfig {
    bool writable_executable_anon = false;
    bool mmap_address_wrap = false;
    bool comm_missing_nul = false;
};

struct Fixture {
    std::vector<uint8_t> bytes;
    std::size_t attrs_offset = 0;
    std::size_t ids_offset = 0;
    std::size_t event_types_offset = 0;
    std::size_t data_offset = 0;
    std::size_t data_size = 0;
    std::size_t feature_table_offset = 0;
    std::size_t feature_data_offset = 0;
    std::vector<std::size_t> event_offsets;
    std::vector<std::size_t> tail_time_offsets;
    std::size_t mmap2_filename_offset = 0;
};

Fixture build_file(const BuildConfig& config = BuildConfig{}) {
    Fixture fixture;
    fixture.bytes.assign(perf_audit::kPerfFileHeaderSize, 0);

    const uint64_t attr_size = 64;
    const uint64_t attrs_size = attr_size + perf_audit::kPerfFileSectionSize;
    fixture.attrs_offset = fixture.bytes.size();
    fixture.bytes.resize(fixture.attrs_offset +
                             static_cast<std::size_t>(attrs_size),
                         0);

    fixture.ids_offset =
        fixture.attrs_offset + static_cast<std::size_t>(attrs_size);
    append_u64(fixture.bytes, 0x1001);
    append_u64(fixture.bytes, 0x1002);

    put_u32(fixture.bytes, fixture.attrs_offset, 0);
    put_u32(fixture.bytes, fixture.attrs_offset + 4,
            static_cast<uint32_t>(attr_size));
    put_u64(fixture.bytes,
            fixture.attrs_offset +
                static_cast<std::size_t>(
                    perf_audit::kPerfEventAttrSampleTypeOffset),
            static_cast<uint64_t>(perf_audit::kPerfSampleTid |
                                  perf_audit::kPerfSampleTime |
                                  perf_audit::kPerfSampleId));
    put_u64(fixture.bytes,
            fixture.attrs_offset +
                static_cast<std::size_t>(
                    perf_audit::kPerfEventAttrFlagsOffset),
            1ULL << 18);
    put_u64(fixture.bytes,
            fixture.attrs_offset + static_cast<std::size_t>(attr_size),
            fixture.ids_offset);
    put_u64(fixture.bytes,
            fixture.attrs_offset + static_cast<std::size_t>(attr_size) + 8,
            16);

    fixture.event_types_offset = fixture.bytes.size();
    fixture.data_offset = fixture.bytes.size();

    std::vector<uint8_t> events;
    std::vector<std::pair<std::size_t, std::size_t>> relative_events;

    {
        std::vector<uint8_t> body;
        append_u32(body, 100);
        append_u32(body, 100);
        append_u64(body, config.mmap_address_wrap ? UINT64_MAX - 0x100ULL
                                                  : 0x7F0000000000ULL);
        append_u64(body, config.mmap_address_wrap ? 0x1000ULL : 0x3000ULL);
        append_u64(body, 0);
        append_u32(body, 8);
        append_u32(body, 0);
        append_u64(body, 0x11223344ULL);
        append_u64(body, 1);
        append_u32(body, config.writable_executable_anon ? 7U : 5U);
        append_u32(body, 0);
        append_cstr(body, config.writable_executable_anon
                              ? std::string()
                              : std::string("/usr/lib/libfoo.so"));
        const AppendedEvent event =
            append_event(events, perf_audit::kPerfRecordMmap2, body,
                         sample_id_tail(100, 100, 1000, 0x2000));
        relative_events.emplace_back(event.offset, event.body_size);
    }

    {
        std::vector<uint8_t> body;
        append_u32(body, 100);
        append_u32(body, 100);
        if (config.comm_missing_nul) {
            body.insert(body.end(), 8, static_cast<uint8_t>('A'));
        } else {
            append_cstr(body, "worker");
        }
        const AppendedEvent event =
            append_event(events, perf_audit::kPerfRecordComm, body,
                         sample_id_tail(100, 100, 1001, 0x2001));
        relative_events.emplace_back(event.offset, event.body_size);
    }

    {
        std::vector<uint8_t> body;
        append_u32(body, 200);
        append_u32(body, 100);
        append_u32(body, 201);
        append_u32(body, 100);
        append_u64(body, 1002);
        const AppendedEvent event =
            append_event(events, perf_audit::kPerfRecordFork, body,
                         sample_id_tail(201, 201, 1002, 0x2002));
        relative_events.emplace_back(event.offset, event.body_size);
    }

    fixture.bytes.insert(fixture.bytes.end(), events.begin(), events.end());
    fixture.data_size = events.size();

    for (const auto& item : relative_events) {
        fixture.event_offsets.push_back(fixture.data_offset + item.first);
        fixture.tail_time_offsets.push_back(fixture.data_offset +
                                            item.first + 8U + item.second + 8U);
    }
    fixture.mmap2_filename_offset = fixture.event_offsets[0] + 8U + 64U;

    fixture.feature_table_offset = fixture.bytes.size();
    fixture.bytes.resize(fixture.feature_table_offset + 32U, 0);
    fixture.feature_data_offset = fixture.bytes.size();
    fixture.bytes.insert(fixture.bytes.end(),
                         {0xDE, 0xAD, 0xBE, 0xEF});
    put_u64(fixture.bytes, fixture.feature_table_offset,
            fixture.feature_data_offset);
    put_u64(fixture.bytes, fixture.feature_table_offset + 8, 4);
    put_u64(fixture.bytes, fixture.feature_table_offset + 16, 0);
    put_u64(fixture.bytes, fixture.feature_table_offset + 24, 0);

    std::memcpy(fixture.bytes.data(), "PERFILE2", 8);
    put_u64(fixture.bytes, 8, perf_audit::kPerfFileHeaderSize);
    put_u64(fixture.bytes, 16, attr_size);
    put_u64(fixture.bytes, 24, fixture.attrs_offset);
    put_u64(fixture.bytes, 32, attrs_size);
    put_u64(fixture.bytes, 40, fixture.data_offset);
    put_u64(fixture.bytes, 48, fixture.data_size);
    put_u64(fixture.bytes, 56, fixture.event_types_offset);
    put_u64(fixture.bytes, 64, 0);
    fixture.bytes[72] = static_cast<uint8_t>(0x02U | 0x08U);
    return fixture;
}

void clear_features(std::vector<uint8_t>& bytes) {
    for (std::size_t i = 72; i < perf_audit::kPerfFileHeaderSize; ++i) {
        bytes[i] = 0;
    }
}

const EventRecord* find_event(const AuditReport& report, uint32_t type) {
    for (const EventRecord& event : report.events) {
        if (event.type == type) {
            return &event;
        }
    }
    return nullptr;
}

void test_header_only() {
    std::vector<uint8_t> bytes(perf_audit::kPerfFileHeaderSize, 0);
    std::memcpy(bytes.data(), "PERFILE2", 8);
    put_u64(bytes, 8, perf_audit::kPerfFileHeaderSize);
    put_u64(bytes, 16, perf_audit::kMinPerfEventAttrSize);
    const AuditReport report = perf_audit::audit(bytes);
    CHECK(report.ok());
    CHECK(report.events.empty());
    CHECK(report.attrs.empty());
}

void test_valid_full_parse() {
    const Fixture fixture = build_file();
    const AuditReport report = perf_audit::audit(fixture.bytes);
    CHECK(report.ok());
    CHECK(report.status == ErrorCode::kOk);
    CHECK(report.header.attr_size == 64);
    CHECK(report.header.has_feature(1));
    CHECK(report.header.has_feature(3));
    CHECK(!report.header.has_feature(0));

    CHECK(report.attrs.size() == 1U);
    CHECK(report.attrs[0].sample_id_all);
    CHECK(report.attrs[0].sample_ids.size() == 2U);
    CHECK(report.attrs[0].sample_ids[0] == 0x1001);
    CHECK(report.attrs[0].sample_ids[1] == 0x1002);

    CHECK(report.features.size() == 2U);
    CHECK(report.features[0].index == 1U);
    CHECK(report.features[0].size == 4);
    CHECK(report.features[1].index == 3U);
    CHECK(report.features[1].size == 0);

    CHECK(report.events.size() == 3U);
    const EventRecord* mmap = find_event(report, perf_audit::kPerfRecordMmap2);
    CHECK(mmap != nullptr);
    if (mmap != nullptr) {
        CHECK(mmap->mmap.has_value());
        CHECK(mmap->mmap->filename == "/usr/lib/libfoo.so");
        CHECK(!mmap->mmap->anonymous);
        CHECK(!mmap->mmap->writable_executable);
        CHECK(mmap->mmap->prot == 5U);
        CHECK(mmap->has_sample_id);
        CHECK(mmap->sample_id_time == 1000);
    }

    const EventRecord* comm = find_event(report, perf_audit::kPerfRecordComm);
    CHECK(comm != nullptr);
    if (comm != nullptr) {
        CHECK(comm->comm.has_value());
        CHECK(comm->comm->comm == "worker");
        CHECK(comm->sample_id_time == 1001);
    }

    const EventRecord* fork = find_event(report, perf_audit::kPerfRecordFork);
    CHECK(fork != nullptr);
    if (fork != nullptr) {
        CHECK(fork->fork.has_value());
        CHECK(fork->fork->pid == 200U);
        CHECK(fork->fork->ppid == 100U);
        CHECK(fork->fork->tid == 201U);
        CHECK(fork->fork->ptid == 100U);
        CHECK(fork->sample_id_time == 1002);
    }
}

void test_bad_magic_and_header_size() {
    {
        Fixture fixture = build_file();
        fixture.bytes[0] = static_cast<uint8_t>('X');
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kBadMagic);
    }
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, 8, 112);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kBadHeaderSize);
    }
}

void test_size_zero_and_small_event() {
    for (uint16_t size : {static_cast<uint16_t>(0),
                          static_cast<uint16_t>(4)}) {
        Fixture fixture = build_file();
        put_u16(fixture.bytes, fixture.event_offsets[0] + 6, size);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kInvalidEventSize);
    }
}

void test_unaligned_and_out_of_bounds_event() {
    {
        Fixture fixture = build_file();
        put_u16(fixture.bytes, fixture.event_offsets[0] + 6, 12);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kUnalignedEventSize);
    }
    {
        Fixture fixture = build_file();
        put_u16(fixture.bytes, fixture.event_offsets[0] + 6, 0xFFF8U);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kEventOutOfBounds);
    }
}

void test_truncated_event_header() {
    Fixture fixture = build_file();
    clear_features(fixture.bytes);
    put_u64(fixture.bytes, 48, 4);
    const AuditReport report = perf_audit::audit(fixture.bytes);
    CHECK(!report.ok());
    CHECK(report.status == ErrorCode::kTruncatedEventHeader);
}

void test_section_overlaps() {
    {
        Fixture fixture = build_file();
        clear_features(fixture.bytes);
        put_u64(fixture.bytes, 40, fixture.attrs_offset);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kSectionOverlap);
    }
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, 56, fixture.data_offset);
        put_u64(fixture.bytes, 64, 8);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kSectionOverlap);
    }
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, fixture.feature_table_offset,
                fixture.attrs_offset);
        put_u64(fixture.bytes, fixture.feature_table_offset + 8, 4);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kSectionOverlap);
    }
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, fixture.feature_table_offset,
                fixture.feature_table_offset);
        put_u64(fixture.bytes, fixture.feature_table_offset + 8, 16);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kSectionOverlap);
    }
}

void test_section_bounds_and_wrap() {
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, fixture.feature_table_offset, UINT64_MAX);
        put_u64(fixture.bytes, fixture.feature_table_offset + 8, 16);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kSectionOverflow);
    }
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, fixture.feature_table_offset,
                fixture.bytes.size() - 2U);
        put_u64(fixture.bytes, fixture.feature_table_offset + 8, 16);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kSectionOutOfBounds);
    }
    {
        Fixture fixture = build_file();
        fixture.bytes[103] =
            static_cast<uint8_t>(fixture.bytes[103] | 0x80U);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kFeatureTableOutOfBounds);
    }
}

void test_attr_errors() {
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, 16, 8);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kBadAttrSize);
    }
    {
        Fixture fixture = build_file();
        put_u32(fixture.bytes, fixture.attrs_offset + 4, 128);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kBadAttrEntry);
    }
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, 32, 81);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kBadAttrsLayout);
    }
}

void test_duplicate_sample_id() {
    Fixture fixture = build_file();
    put_u64(fixture.bytes, fixture.ids_offset + 8, 0x1001);
    const AuditReport report = perf_audit::audit(fixture.bytes);
    CHECK(!report.ok());
    CHECK(report.status == ErrorCode::kDuplicateSampleId);
}

void test_ids_section_errors() {
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, fixture.attrs_offset + 64 + 8, 12);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kIdsSectionMisaligned);
    }
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, fixture.attrs_offset + 64,
                fixture.bytes.size() - 4U);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kIdsSectionOutOfBounds);
    }
}

void test_mmap2_address_wrap() {
    BuildConfig config;
    config.mmap_address_wrap = true;
    const Fixture fixture = build_file(config);
    const AuditReport report = perf_audit::audit(fixture.bytes);
    CHECK(!report.ok());
    CHECK(report.status == ErrorCode::kAddressOverflow);
}

void test_wx_anonymous_mapping_warning() {
    BuildConfig config;
    config.writable_executable_anon = true;
    const Fixture fixture = build_file(config);
    const AuditReport report = perf_audit::audit(fixture.bytes);
    CHECK(report.ok());
    CHECK(report.has_warning(ErrorCode::kWritableExecutableMapping));
    const EventRecord* mmap = find_event(report, perf_audit::kPerfRecordMmap2);
    CHECK(mmap != nullptr);
    if (mmap != nullptr) {
        CHECK(mmap->mmap.has_value());
        CHECK(mmap->mmap->anonymous);
        CHECK(mmap->mmap->writable_executable);
        CHECK(mmap->mmap->prot == 7U);
    }
}

void test_comm_missing_nul() {
    BuildConfig config;
    config.comm_missing_nul = true;
    const Fixture fixture = build_file(config);
    const AuditReport report = perf_audit::audit(fixture.bytes);
    CHECK(!report.ok());
    CHECK(report.status == ErrorCode::kBadString);
}

void test_comm_short_payload() {
    Fixture fixture = build_file();
    put_u64(fixture.bytes, fixture.attrs_offset + 40, 0);
    put_u16(fixture.bytes, fixture.event_offsets[1] + 6, 8);
    const AuditReport report = perf_audit::audit(fixture.bytes);
    CHECK(!report.ok());
    CHECK(report.status == ErrorCode::kBadCommLayout);
}

void test_mmap_control_byte() {
    Fixture fixture = build_file();
    fixture.bytes[fixture.mmap2_filename_offset] = static_cast<uint8_t>(0x01U);
    const AuditReport report = perf_audit::audit(fixture.bytes);
    CHECK(!report.ok());
    CHECK(report.status == ErrorCode::kBadString);
}

void test_timestamp_regression_and_equal() {
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, fixture.tail_time_offsets[1], 999);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kTimestampRegression);
    }
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, fixture.tail_time_offsets[1], 1000);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(report.ok());
    }
}

void test_sample_id_truncation() {
    Fixture fixture = build_file();
    put_u16(fixture.bytes, fixture.event_offsets[1] + 6, 16);
    const AuditReport report = perf_audit::audit(fixture.bytes);
    CHECK(!report.ok());
    CHECK(report.status == ErrorCode::kSampleIdTruncated);
}

void test_header_overlap_and_null_buffer() {
    {
        Fixture fixture = build_file();
        put_u64(fixture.bytes, 40, 0);
        const AuditReport report = perf_audit::audit(fixture.bytes);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kSectionOverlapsHeader);
    }
    {
        const AuditReport report = perf_audit::audit(nullptr, 8);
        CHECK(!report.ok());
        CHECK(report.status == ErrorCode::kNullBuffer);
    }
}

struct TestCase {
    const char* name;
    void (*function)();
};

}  // namespace

int main() {
    const TestCase tests[] = {
        {"header_only", test_header_only},
        {"valid_full_parse", test_valid_full_parse},
        {"bad_magic_and_header_size", test_bad_magic_and_header_size},
        {"size_zero_and_small_event", test_size_zero_and_small_event},
        {"unaligned_and_out_of_bounds_event",
         test_unaligned_and_out_of_bounds_event},
        {"truncated_event_header", test_truncated_event_header},
        {"section_overlaps", test_section_overlaps},
        {"section_bounds_and_wrap", test_section_bounds_and_wrap},
        {"attr_errors", test_attr_errors},
        {"duplicate_sample_id", test_duplicate_sample_id},
        {"ids_section_errors", test_ids_section_errors},
        {"mmap2_address_wrap", test_mmap2_address_wrap},
        {"wx_anonymous_mapping_warning", test_wx_anonymous_mapping_warning},
        {"comm_missing_nul", test_comm_missing_nul},
        {"comm_short_payload", test_comm_short_payload},
        {"mmap_control_byte", test_mmap_control_byte},
        {"timestamp_regression_and_equal", test_timestamp_regression_and_equal},
        {"sample_id_truncation", test_sample_id_truncation},
        {"header_overlap_and_null_buffer", test_header_overlap_and_null_buffer},
    };

    for (const TestCase& test : tests) {
        const int before = g_failures;
        test.function();
        std::printf("[%s] %s\n", g_failures == before ? "PASS" : "FAIL",
                    test.name);
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d assertion(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all %zu tests passed\n",
                sizeof(tests) / sizeof(tests[0]));
    return 0;
}
