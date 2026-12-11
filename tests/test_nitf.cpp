#include "nitf_builder.hpp"

#include <nitf/decoder.hpp>

#include <array>
#include <cstring>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
using namespace nitf_test;

#define CHECK(condition)                                                                         \
    do {                                                                                        \
        if (!(condition)) {                                                                    \
            std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':'           \
                      << __LINE__ << '\n';                                                     \
            ++g_failures;                                                                       \
        }                                                                                       \
    } while (0)

#define CHECK_EQ(actual, expected)                                                              \
    do {                                                                                        \
        const auto& check_actual = (actual);                                                   \
        const auto& check_expected = (expected);                                                \
        if (!(check_actual == check_expected)) {                                                \
            std::cerr << "CHECK_EQ failed: " << #actual << " != " << #expected << " at "        \
                      << __FILE__ << ':' << __LINE__ << '\n';                                   \
            ++g_failures;                                                                       \
        }                                                                                       \
    } while (0)

using nitf_test::Bytes;

Bytes bytes_from_string(std::string value) {
    Bytes result;
    result.reserve(value.size());
    for (char character : value) {
        result.push_back(std::byte{static_cast<unsigned char>(character)});
    }
    return result;
}

struct RecordedEvent {
    nitf::EventKind kind = nitf::EventKind::StreamStart;
    std::uint64_t offset = 0;
    std::string text;
    std::array<std::uint32_t, 5> counts{};
    std::uint64_t field_a = 0;
    std::uint64_t field_b = 0;
    nitf::SegmentKind segment_kind = nitf::SegmentKind::Image;
    std::uint32_t segment_index = 0;
    std::string location;
    std::string tag;
    std::string identifier;
    std::string error_code;
    std::string message;
    std::uint32_t tre_length = 0;
    Bytes tre_payload;
    std::uint64_t data_offset = 0;
    Bytes data;
    bool data_last = false;

    bool operator==(const RecordedEvent& other) const {
        return kind == other.kind && offset == other.offset && text == other.text &&
               counts == other.counts && field_a == other.field_a && field_b == other.field_b &&
               segment_kind == other.segment_kind && segment_index == other.segment_index &&
               location == other.location && tag == other.tag && identifier == other.identifier &&
               error_code == other.error_code && message == other.message &&
               tre_length == other.tre_length && tre_payload == other.tre_payload &&
               data_offset == other.data_offset && data == other.data &&
               data_last == other.data_last;
    }
};

struct Recorder {
    std::vector<RecordedEvent> events;

    void operator()(const nitf::Event& event) {
        RecordedEvent record;
        record.kind = event.kind;
        record.offset = event.offset;

        if (event.kind == nitf::EventKind::FileHeader) {
            record.text = event.file_header.version;
            record.counts = event.file_header.counts;
            record.field_a = event.file_header.header_length;
            record.field_b = event.file_header.file_length;
        } else if (event.kind == nitf::EventKind::DirectoryEntry) {
            record.segment_kind = event.directory.kind;
            record.segment_index = event.directory.index;
            record.field_a = event.directory.header_length;
            record.field_b = event.directory.data_length;
        } else if (event.kind == nitf::EventKind::SegmentStart ||
                   event.kind == nitf::EventKind::SegmentEnd) {
            record.segment_kind = event.segment.kind;
            record.segment_index = event.segment.index;
            record.identifier = event.segment.identifier;
            record.field_a = event.segment.header_length;
            record.field_b = event.segment.data_length;
        } else if (event.kind == nitf::EventKind::Tre) {
            record.location = event.tre.location;
            record.segment_kind = event.tre.segment_kind;
            record.segment_index = event.tre.segment_index;
            record.tag = event.tre.tag;
            record.tre_length = event.tre.length;
            record.tre_payload.assign(event.tre.payload.begin(), event.tre.payload.end());
        } else if (event.kind == nitf::EventKind::Data) {
            record.segment_kind = event.data.kind;
            record.segment_index = event.data.segment_index;
            record.data_offset = event.data.segment_offset;
            record.data_last = event.data.last;
            record.data.assign(event.data.bytes.begin(), event.data.bytes.end());
        } else if (event.kind == nitf::EventKind::Error) {
            record.error_code = nitf::to_string(event.error.code);
            record.message = event.error.message;
            record.field_a = event.error.expected;
            record.field_b = event.error.actual;
        } else if (event.kind == nitf::EventKind::Recovery) {
            record.error_code = nitf::to_string(event.recovery.previous_code);
            record.message = event.recovery.message;
        }

        events.push_back(std::move(record));
    }
};

struct DecodeRun {
    std::vector<RecordedEvent> events;
    nitf::DecodeStats stats;
};

DecodeRun run_decode(const Bytes& input, std::size_t chunk_size,
                    nitf::Options options = {}) {
    Recorder recorder;
    nitf::Decoder decoder([&](const nitf::Event& event) { recorder(event); }, options);

    if (input.empty()) {
        decoder.feed({});
    } else {
        for (std::size_t offset = 0; offset < input.size(); offset += chunk_size) {
            const std::size_t length = std::min(chunk_size, input.size() - offset);
            decoder.feed(std::span<const std::byte>(input.data() + offset, length));
        }
    }

    const nitf::DecodeStats stats = decoder.finish();
    DecodeRun result;
    result.events = std::move(recorder.events);
    result.stats = stats;
    return result;
}

void check_chunk_equivalence(const Bytes& input, nitf::Options options = {}) {
    const DecodeRun whole = run_decode(input, input.empty() ? 1U : input.size(), options);
    for (const std::size_t chunk_size : {1U, 2U, 3U, 7U, 16U, 64U, 4096U, 100000U}) {
        const DecodeRun chunked = run_decode(input, chunk_size, options);
        if (!(chunked.events == whole.events)) {
            std::cerr << "chunk event mismatch for chunk_size=" << chunk_size
                      << " events=" << chunked.events.size() << " whole=" << whole.events.size()
                      << '\n';
            for (std::size_t i = 0; i < std::min(chunked.events.size(), whole.events.size()); ++i) {
                if (!(chunked.events[i] == whole.events[i])) {
                    std::cerr << "first mismatch at event " << i << " kinds "
                              << static_cast<int>(chunked.events[i].kind) << " vs "
                              << static_cast<int>(whole.events[i].kind) << " offsets "
                              << chunked.events[i].offset << " vs " << whole.events[i].offset
                              << " tags " << chunked.events[i].tag << " vs "
                              << whole.events[i].tag << '\n';
                    break;
                }
            }
            ++g_failures;
        }
        CHECK_EQ(chunked.stats.outcome, whole.stats.outcome);
        CHECK_EQ(chunked.stats.tre_count, whole.stats.tre_count);
        CHECK_EQ(chunked.stats.error_count, whole.stats.error_count);
    }
}

void check_random_chunk_equivalence(const Bytes& input, std::uint64_t seed,
                                    int iterations, nitf::Options options = {}) {
    const DecodeRun whole = run_decode(input, input.empty() ? 1U : input.size(), options);
    std::uint64_t state = seed == 0 ? 0x9e3779b97f4a7c15ULL : seed;
    for (int iteration = 0; iteration < iterations; ++iteration) {
        state ^= state << 13U;
        state ^= state >> 7U;
        state ^= state << 17U;
        const std::size_t chunk_size = 1U + static_cast<std::size_t>(state % 4096U);
        const DecodeRun chunked = run_decode(input, chunk_size, options);
        if (!(chunked.events == whole.events)) {
            std::cerr << "random chunk mismatch seed=" << seed << " iteration="
                      << iteration << " chunk=" << chunk_size
                      << " events=" << chunked.events.size()
                      << " whole=" << whole.events.size() << '\n';
            ++g_failures;
        }
        CHECK_EQ(chunked.stats.outcome, whole.stats.outcome);
        CHECK_EQ(chunked.stats.tre_count, whole.stats.tre_count);
    }
}

TestFile make_rich_file() {
    TestFile file;
    file.file_user_tres = {nitf_test::make_tre("FILEUD", "file-user-payload")};
    file.file_extended_tres = {nitf_test::make_tre("FILEX0", "file-extended-payload")};

    TestSegment image;
    image.kind = nitf::SegmentKind::Image;
    image.identifier = "IMG0000001";
    image.data = nitf_test::repeating_bytes(123U, std::byte{0xA5});
    image.user_tres = {nitf_test::make_tre("UDT001", "user-image-tre")};
    image.extended_tres = {nitf_test::make_tre("IMT001", "image-tre-payload")};
    file.segments.push_back(image);

    TestSegment graphic;
    graphic.kind = nitf::SegmentKind::Graphic;
    graphic.identifier = "GRP0000001";
    graphic.data = bytes_from_string("GRAPHIC-DATA");
    graphic.extended_tres = {nitf_test::make_tre("GRP001", "graphic-tre-payload")};
    file.segments.push_back(graphic);

    TestSegment text;
    text.kind = nitf::SegmentKind::Text;
    text.identifier = "TXT0001";
    text.data = bytes_from_string("TEXT-DATA-PAYLOAD");
    text.extended_tres = {nitf_test::make_tre("TXT001", "text-tre-payload")};
    file.segments.push_back(text);

    TestSegment des;
    des.kind = nitf::SegmentKind::DataExtension;
    des.identifier = "TRE_OVERFLOW";
    des.des_overflow = true;
    des.extended_tres = {nitf_test::make_tre("OVF001", "overflow-one"),
                         nitf_test::make_tre("OVF002", "overflow-two-payload")};
    file.segments.push_back(des);

    TestSegment reserved;
    reserved.kind = nitf::SegmentKind::ReservedExtension;
    reserved.identifier = "RESV000001";
    reserved.data = bytes_from_string("RES-DATA");
    file.segments.push_back(reserved);
    return file;
}

std::size_t find_bytes(const Bytes& haystack, const std::string& needle) {
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (static_cast<unsigned char>(haystack[i + j]) !=
                static_cast<unsigned char>(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return i;
        }
    }
    return std::string::npos;
}

void test_empty_stream() {
    const DecodeRun run = run_decode(Bytes{}, 1U);
    CHECK_EQ(run.stats.outcome, nitf::FinishOutcome::Empty);
    CHECK_EQ(run.events.size(), 1U);
    CHECK_EQ(run.events.front().kind, nitf::EventKind::StreamEnd);
}

void test_zero_image_file() {
    const Bytes file = nitf_test::build_nitf(TestFile{});
    check_chunk_equivalence(file);
    const DecodeRun run = run_decode(file, file.size());
    CHECK_EQ(run.stats.outcome, nitf::FinishOutcome::ZeroImage);
    CHECK_EQ(run.stats.documents, 1U);
    CHECK_EQ(run.stats.segments[0], 0U);
    CHECK_EQ(run.stats.tre_count, 0U);

    bool saw_file_header = false;
    bool saw_directory = false;
    for (const RecordedEvent& event : run.events) {
        if (event.kind == nitf::EventKind::FileHeader) {
            saw_file_header = true;
            CHECK_EQ(event.counts[0], 0U);
            CHECK_EQ(event.counts[1], 0U);
            CHECK_EQ(event.counts[2], 0U);
            CHECK_EQ(event.counts[3], 0U);
            CHECK_EQ(event.counts[4], 0U);
        }
        if (event.kind == nitf::EventKind::DirectoryEntry) {
            saw_directory = true;
        }
    }
    CHECK(saw_file_header);
    CHECK(!saw_directory);
}

void test_rich_file_and_chunk_equivalence() {
    const TestFile specification = make_rich_file();
    const Bytes file = nitf_test::build_nitf(specification);
    check_chunk_equivalence(file);
    check_random_chunk_equivalence(file, 0x123456789abcdef0ULL, 256);

    const DecodeRun run = run_decode(file, file.size());
    CHECK_EQ(run.stats.outcome, nitf::FinishOutcome::Complete);
    CHECK_EQ(run.stats.documents, 1U);
    CHECK_EQ(run.stats.segments[0], 1U);
    CHECK_EQ(run.stats.segments[1], 1U);
    CHECK_EQ(run.stats.segments[2], 1U);
    CHECK_EQ(run.stats.segments[3], 1U);
    CHECK_EQ(run.stats.segments[4], 1U);
    CHECK_EQ(run.stats.tre_count, 8U);

    std::uint64_t expected_data_bytes = 123U + bytes_from_string("GRAPHIC-DATA").size() +
                                        bytes_from_string("TEXT-DATA-PAYLOAD").size() +
                                        nitf_test::make_tre("OVF001", "overflow-one").size() +
                                        nitf_test::make_tre("OVF002", "overflow-two-payload").size() +
                                        bytes_from_string("RES-DATA").size();
    CHECK_EQ(run.stats.data_bytes, expected_data_bytes);

    const std::vector<std::string> expected_tags = {
        "FILEUD", "FILEX0", "UDT001", "IMT001", "GRP001", "TXT001", "OVF001", "OVF002"};
    const std::vector<std::string> expected_payloads = {
        "file-user-payload", "file-extended-payload", "user-image-tre", "image-tre-payload",
        "graphic-tre-payload", "text-tre-payload", "overflow-one", "overflow-two-payload"};

    std::size_t tre_index = 0;
    for (const RecordedEvent& event : run.events) {
        if (event.kind != nitf::EventKind::Tre) {
            continue;
        }
        CHECK(tre_index < expected_tags.size());
        if (tre_index < expected_tags.size()) {
            CHECK_EQ(event.tag, expected_tags[tre_index]);
            const std::string payload(reinterpret_cast<const char*>(event.tre_payload.data()),
                                      event.tre_payload.size());
            CHECK_EQ(payload, expected_payloads[tre_index]);
            CHECK_EQ(event.tre_length, expected_payloads[tre_index].size());
            const std::size_t tag_offset = find_bytes(file, event.tag);
            CHECK(tag_offset != std::string::npos);
            CHECK_EQ(event.offset, static_cast<std::uint64_t>(tag_offset));
        }
        ++tre_index;
    }
    CHECK_EQ(tre_index, expected_tags.size());

    for (std::size_t kind = 0; kind < 5; ++kind) {
        Bytes collected;
        for (const RecordedEvent& event : run.events) {
            if (event.kind == nitf::EventKind::Data &&
                static_cast<std::size_t>(event.segment_kind) == kind) {
                collected.insert(collected.end(), event.data.begin(), event.data.end());
            }
        }
        if (kind == 0) {
            CHECK(collected == nitf_test::repeating_bytes(123U, std::byte{0xA5}));
        } else if (kind == 1) {
            CHECK(collected == bytes_from_string("GRAPHIC-DATA"));
        } else if (kind == 2) {
            CHECK(collected == bytes_from_string("TEXT-DATA-PAYLOAD"));
        } else if (kind == 3) {
            const Bytes expected = nitf_test::make_tre_stream(
                {nitf_test::make_tre("OVF001", "overflow-one"),
                 nitf_test::make_tre("OVF002", "overflow-two-payload")});
            CHECK(collected == expected);
        } else {
            CHECK(collected == bytes_from_string("RES-DATA"));
        }
    }
}

Bytes append_bytes(Bytes prefix, const Bytes& suffix) {
    prefix.insert(prefix.end(), suffix.begin(), suffix.end());
    return prefix;
}

void check_recovery_case(Bytes corrupted, std::string expected_code,
                         std::uint64_t expected_offset, const Bytes& good,
                         std::uint64_t expected_tre_count = 8U) {
    const std::uint64_t corrupted_size = corrupted.size();
    const Bytes combined = append_bytes(std::move(corrupted), good);
    check_chunk_equivalence(combined);

    const DecodeRun run = run_decode(combined, combined.size());
    CHECK_EQ(run.stats.outcome, nitf::FinishOutcome::Recovered);
    CHECK_EQ(run.stats.recovery_count, 1U);
    CHECK_EQ(run.stats.documents, 1U);
    CHECK_EQ(run.stats.tre_count, expected_tre_count);

    bool found_error = false;
    bool found_recovery = false;
    for (const RecordedEvent& event : run.events) {
        if (event.kind == nitf::EventKind::Error && !found_error) {
            CHECK_EQ(event.error_code, expected_code);
            CHECK_EQ(event.offset, expected_offset);
            found_error = true;
        }
        if (event.kind == nitf::EventKind::Recovery) {
            CHECK_EQ(event.offset, corrupted_size);
            found_recovery = true;
        }
    }
    CHECK(found_error);
    CHECK(found_recovery);
}

void test_error_recovery() {
    const Bytes good = nitf_test::build_nitf(make_rich_file());

    Bytes bad_version = good;
    bad_version[4] = std::byte{'X'};
    check_recovery_case(bad_version, "invalid_version", 4U, good);

    Bytes bad_magic = Bytes(16U, std::byte{'G'});
    check_recovery_case(bad_magic, "invalid_magic", 0U, good);

    Bytes bad_number = good;
    bad_number[349] = std::byte{'X'};
    check_recovery_case(bad_number, "non_numeric_field", 349U, good);

    Bytes bad_length = good;
    const std::string wrong_fl = "999999999999";
    std::memcpy(bad_length.data() + 349U, wrong_fl.data(), wrong_fl.size());
    check_recovery_case(bad_length, "length_conflict", 349U, good, 10U);

    TestFile tre_file;
    TestSegment image;
    image.kind = nitf::SegmentKind::Image;
    image.identifier = "IMGBAD0001";
    image.data = bytes_from_string("X");
    image.extended_tres = {nitf_test::make_tre("BADTRE", "abc")};
    tre_file.segments.push_back(image);
    Bytes bad_tre = nitf_test::build_nitf(tre_file);
    const std::size_t tag_offset = find_bytes(bad_tre, "BADTRE");
    CHECK(tag_offset != std::string::npos);
    if (tag_offset != std::string::npos) {
        const std::size_t cel_offset = tag_offset + 6U;
        const std::string bad_cel = "99999";
        std::memcpy(bad_tre.data() + cel_offset, bad_cel.data(), bad_cel.size());
        check_recovery_case(bad_tre, "tre_length_out_of_range",
                            static_cast<std::uint64_t>(cel_offset), good);

        const DecodeRun alone = run_decode(bad_tre, bad_tre.size());
        CHECK_EQ(alone.stats.outcome, nitf::FinishOutcome::Failed);
        bool found = false;
        for (const RecordedEvent& event : alone.events) {
            if (event.kind == nitf::EventKind::Error &&
                event.error_code == "tre_length_out_of_range") {
                CHECK_EQ(event.offset, static_cast<std::uint64_t>(cel_offset));
                found = true;
            }
        }
        CHECK(found);
    }
}

void test_truncation() {
    const Bytes file = nitf_test::build_nitf(make_rich_file());
    const Bytes half = Bytes(file.begin(), file.begin() + file.size() / 2U);
    const Bytes tail_missing = Bytes(file.begin(), file.end() - 1U);
    const Bytes header_only = Bytes(file.begin(), file.begin() + 100U);

    for (const Bytes& truncated : {half, tail_missing, header_only}) {
        check_chunk_equivalence(truncated);
        const DecodeRun run = run_decode(truncated, truncated.size());
        CHECK_EQ(run.stats.outcome, nitf::FinishOutcome::Truncated);
        bool found_truncation = false;
        for (const RecordedEvent& event : run.events) {
            if (event.kind == nitf::EventKind::Error &&
                event.error_code == "truncated") {
                found_truncation = true;
                CHECK(event.offset <= truncated.size());
            }
        }
        CHECK(found_truncation);
    }
}

void test_concatenated_valid_documents() {
    const Bytes good = nitf_test::build_nitf(make_rich_file());
    const Bytes two = append_bytes(good, good);
    check_chunk_equivalence(two);

    const DecodeRun run = run_decode(two, two.size());
    CHECK_EQ(run.stats.outcome, nitf::FinishOutcome::Complete);
    CHECK_EQ(run.stats.documents, 2U);
    CHECK_EQ(run.stats.tre_count, 16U);
    std::size_t starts = 0;
    std::size_t ends = 0;
    for (const RecordedEvent& event : run.events) {
        starts += event.kind == nitf::EventKind::DocumentStart;
        ends += event.kind == nitf::EventKind::DocumentEnd;
    }
    CHECK_EQ(starts, 2U);
    CHECK_EQ(ends, 2U);
}

} // namespace

int main() {
    test_empty_stream();
    test_zero_image_file();
    test_rich_file_and_chunk_equivalence();
    test_error_recovery();
    test_truncation();
    test_concatenated_valid_documents();

    if (g_failures == 0) {
        std::cout << "nitf tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " nitf test check(s) failed\n";
    return 1;
}
