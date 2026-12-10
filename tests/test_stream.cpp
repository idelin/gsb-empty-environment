#include "etf/stream.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace etf;
using Bytes = std::vector<std::uint8_t>;

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                          \
        if (!(condition)) {                                                                       \
            std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':' << __LINE__  \
                      << '\n';                                                                    \
            ++g_failures;                                                                         \
        }                                                                                         \
    } while (false)

#define CHECK_EQ(actual, expected)                                                                \
    do {                                                                                          \
        auto&& check_actual = (actual);                                                           \
        auto&& check_expected = (expected);                                                       \
        if (!(check_actual == check_expected)) {                                                  \
            std::cerr << "CHECK_EQ failed: " << #actual << " == " << #expected << " at "           \
                      << __FILE__ << ':' << __LINE__ << " (" << static_cast<std::uint64_t>(check_actual) \
                      << " vs " << static_cast<std::uint64_t>(check_expected) << ")\n";            \
            ++g_failures;                                                                         \
        }                                                                                         \
    } while (false)

#define CHECK_BYTES_EQ(actual, expected)                                                          \
    do {                                                                                          \
        if (!((actual) == (expected))) {                                                          \
            std::cerr << "CHECK_BYTES_EQ failed at " << __FILE__ << ':' << __LINE__ << '\n';       \
            ++g_failures;                                                                         \
        }                                                                                         \
    } while (false)

Bytes bytes_from_string(std::string_view value) {
    return Bytes(reinterpret_cast<const std::uint8_t*>(value.data()),
                 reinterpret_cast<const std::uint8_t*>(value.data()) + value.size());
}

void append_be16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_be32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_be64(Bytes& out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8)
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
}

Bytes versioned(Bytes term) {
    Bytes result{ETF_VERSION};
    result.insert(result.end(), term.begin(), term.end());
    return result;
}

Bytes atom_utf8(std::string_view name) {
    Bytes result{TAG_ATOM_UTF8};
    append_be16(result, static_cast<std::uint16_t>(name.size()));
    result.insert(result.end(), name.data(), name.data() + name.size());
    return result;
}

Bytes small_atom_utf8(std::string_view name) {
    Bytes result{TAG_SMALL_ATOM_UTF8, static_cast<std::uint8_t>(name.size())};
    result.insert(result.end(), name.data(), name.data() + name.size());
    return result;
}

Bytes small_integer(std::uint8_t value) { return Bytes{TAG_SMALL_INTEGER, value}; }

Bytes integer(std::int32_t value) {
    Bytes result{TAG_INTEGER};
    append_be32(result, static_cast<std::uint32_t>(value));
    return result;
}

Bytes new_float(double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    Bytes result{TAG_NEW_FLOAT};
    append_be64(result, bits);
    return result;
}

Bytes old_float(std::string_view text) {
    CHECK(text.size() <= 31);
    Bytes result{TAG_FLOAT};
    result.insert(result.end(), text.data(), text.data() + text.size());
    result.resize(32, ' ');
    result[0] = TAG_FLOAT;
    return result;
}

Bytes nil_term() { return Bytes{TAG_NIL}; }

Bytes tuple(const std::vector<Bytes>& elements) {
    Bytes result;
    if (elements.size() <= 255) {
        result.push_back(TAG_SMALL_TUPLE);
        result.push_back(static_cast<std::uint8_t>(elements.size()));
    } else {
        result.push_back(TAG_LARGE_TUPLE);
        append_be32(result, static_cast<std::uint32_t>(elements.size()));
    }
    for (const Bytes& element : elements) result.insert(result.end(), element.begin(), element.end());
    return result;
}

Bytes list(const std::vector<Bytes>& elements, Bytes tail = nil_term()) {
    Bytes result{TAG_LIST};
    append_be32(result, static_cast<std::uint32_t>(elements.size()));
    for (const Bytes& element : elements) result.insert(result.end(), element.begin(), element.end());
    result.insert(result.end(), tail.begin(), tail.end());
    return result;
}

Bytes map(const std::vector<std::pair<Bytes, Bytes>>& entries) {
    Bytes result{TAG_MAP};
    append_be32(result, static_cast<std::uint32_t>(entries.size()));
    for (const auto& [key, value] : entries) {
        result.insert(result.end(), key.begin(), key.end());
        result.insert(result.end(), value.begin(), value.end());
    }
    return result;
}

Bytes binary(std::string_view value) {
    Bytes result{TAG_BINARY};
    append_be32(result, static_cast<std::uint32_t>(value.size()));
    result.insert(result.end(), value.data(), value.data() + value.size());
    return result;
}

Bytes bit_binary(const Bytes& data, std::uint8_t trailing_bits) {
    Bytes result{TAG_BIT_BINARY};
    append_be32(result, static_cast<std::uint32_t>(data.size()));
    result.push_back(trailing_bits);
    result.insert(result.end(), data.begin(), data.end());
    return result;
}

Bytes big_integer(const Bytes& little_endian_digits, std::uint8_t sign = 0, bool wide = false) {
    Bytes result;
    if (wide) {
        result.push_back(TAG_LARGE_BIG);
        append_be32(result, static_cast<std::uint32_t>(little_endian_digits.size()));
    } else {
        result.push_back(TAG_SMALL_BIG);
        result.push_back(static_cast<std::uint8_t>(little_endian_digits.size()));
    }
    result.push_back(sign);
    result.insert(result.end(), little_endian_digits.begin(), little_endian_digits.end());
    return result;
}

Bytes atom_cache_ref(std::uint8_t index) { return Bytes{TAG_ATOM_CACHE_REF, index}; }

struct CacheSpec {
    std::uint8_t segment = 0;
    bool is_new = false;
    std::uint8_t internal_index = 0;
    std::string name;
};

Bytes distribution_header(const std::vector<CacheSpec>& specs) {
    Bytes result{ETF_VERSION, TAG_DISTRIBUTION_HEADER, static_cast<std::uint8_t>(specs.size())};
    const std::size_t flag_count = (specs.size() + 1U) / 2U;
    Bytes flags(flag_count, 0);
    for (std::uint8_t i = 0; i < specs.size(); ++i) {
        const std::uint8_t nibble =
            static_cast<std::uint8_t>((specs[i].is_new ? 0x08U : 0U) | (specs[i].segment & 0x07U));
        if (i % 2U == 0) flags[i / 2U] |= nibble;
        else flags[i / 2U] |= static_cast<std::uint8_t>(nibble << 4);
    }
    result.insert(result.end(), flags.begin(), flags.end());
    for (const CacheSpec& spec : specs) {
        result.push_back(spec.internal_index);
        if (spec.is_new) {
            CHECK(spec.name.size() <= 255);
            result.push_back(static_cast<std::uint8_t>(spec.name.size()));
            result.insert(result.end(), spec.name.begin(), spec.name.end());
        }
    }
    return result;
}

struct Record {
    EventKind kind = EventKind::DocumentStart;
    std::uint64_t offset = 0;
    std::uint64_t end_offset = 0;
    std::uint32_t depth = 0;
    std::uint32_t index = 0;
    std::uint64_t count = 0;
    std::uint8_t flags = 0;
    std::uint8_t sign = 0;
    std::uint8_t trailing_bits = 0;
    bool utf8 = false;
    std::int64_t integer = 0;
    std::uint64_t float_bits = 0;
    Bytes data;
};

bool same_record(const Record& left, const Record& right) {
    return left.kind == right.kind && left.offset == right.offset &&
           left.end_offset == right.end_offset && left.depth == right.depth &&
           left.index == right.index && left.count == right.count && left.flags == right.flags &&
           left.sign == right.sign && left.trailing_bits == right.trailing_bits &&
           left.utf8 == right.utf8 && left.integer == right.integer &&
           left.float_bits == right.float_bits && left.data == right.data;
}

struct Trace {
    std::vector<Record> records;
    Bytes payload;
    bool collecting_payload = false;

    void on_event(const Event& event) {
        if (event.kind == EventKind::BinaryData || event.kind == EventKind::BitBinaryData ||
            event.kind == EventKind::BigIntegerDigits) {
            payload.insert(payload.end(), event.data.begin(), event.data.end());
            return;
        }

        Record record;
        record.kind = event.kind;
        record.offset = event.offset;
        record.end_offset = event.end_offset;
        record.depth = event.depth;
        record.index = event.index;
        record.count = event.count;
        record.flags = event.flags;
        record.sign = event.sign;
        record.trailing_bits = event.trailing_bits;
        record.utf8 = event.utf8;
        record.integer = event.integer;
        double float_value = event.real;
        std::memcpy(&record.float_bits, &float_value, sizeof(record.float_bits));
        record.data.assign(event.data.begin(), event.data.end());

        if (event.kind == EventKind::BinaryBegin || event.kind == EventKind::BitBinaryBegin ||
            event.kind == EventKind::BigIntegerBegin) {
            payload.clear();
            collecting_payload = true;
        } else if (event.kind == EventKind::BinaryEnd || event.kind == EventKind::BitBinaryEnd ||
                   event.kind == EventKind::BigIntegerEnd) {
            record.data = payload;
            collecting_payload = false;
            payload.clear();
        }
        records.push_back(std::move(record));
    }
};

ParseResult run_whole(const Bytes& data, Trace* trace = nullptr, Options options = {}) {
    StreamParser parser([trace](const Event& event) {
        if (trace) trace->on_event(event);
    }, options);
    FeedResult feed = parser.feed(std::span<const std::uint8_t>(data.data(), data.size()));
    if (!feed.ok) return ParseResult{false, parser.error()};
    return parser.finish();
}

ParseResult run_byte_by_byte(const Bytes& data, Trace* trace = nullptr, Options options = {}) {
    StreamParser parser([trace](const Event& event) {
        if (trace) trace->on_event(event);
    }, options);
    for (std::size_t i = 0; i < data.size(); ++i) {
        const Bytes chunk{data[i]};
        FeedResult feed = parser.feed(chunk);
        if (!feed.ok) return ParseResult{false, parser.error()};
    }
    return parser.finish();
}

ParseResult run_chunks(const Bytes& data, const std::vector<std::size_t>& cuts, Trace* trace = nullptr,
                       Options options = {}) {
    StreamParser parser([trace](const Event& event) {
        if (trace) trace->on_event(event);
    }, options);
    std::size_t start = 0;
    for (std::size_t cut : cuts) {
        if (cut <= start || cut > data.size()) continue;
        FeedResult feed = parser.feed(std::span<const std::uint8_t>(data.data() + start, cut - start));
        if (!feed.ok) return ParseResult{false, parser.error()};
        start = cut;
    }
    if (start < data.size()) {
        FeedResult feed = parser.feed(std::span<const std::uint8_t>(data.data() + start, data.size() - start));
        if (!feed.ok) return ParseResult{false, parser.error()};
    }
    return parser.finish();
}

bool traces_equal(const Trace& left, const Trace& right, const char* label) {
    if (left.records.size() != right.records.size()) {
        std::cerr << label << ": record count mismatch " << left.records.size() << " vs "
                  << right.records.size() << '\n';
        ++g_failures;
        return false;
    }
    for (std::size_t i = 0; i < left.records.size(); ++i) {
        if (!same_record(left.records[i], right.records[i])) {
            std::cerr << label << ": record " << i << " mismatch kind "
                      << event_kind_name(left.records[i].kind) << " vs "
                      << event_kind_name(right.records[i].kind) << " offset "
                      << left.records[i].offset << " vs " << right.records[i].offset << '\n';
            ++g_failures;
            return false;
        }
    }
    return true;
}

const Record* find_record(const Trace& trace, EventKind kind, std::size_t occurrence = 0) {
    std::size_t seen = 0;
    for (const Record& record : trace.records) {
        if (record.kind == kind && seen++ == occurrence) return &record;
    }
    return nullptr;
}

void check_split_equivalence(const Bytes& data, const char* label) {
    Trace whole;
    ParseResult whole_result = run_whole(data, &whole);
    if (!whole_result.ok) {
        std::cerr << label << ": whole parse failed: " << error_code_name(whole_result.error.code)
                  << " at " << whole_result.error.offset << " " << whole_result.error.message << '\n';
        ++g_failures;
        return;
    }

    Trace bytes;
    ParseResult byte_result = run_byte_by_byte(data, &bytes);
    if (!byte_result.ok) {
        std::cerr << label << ": byte-wise parse failed: " << error_code_name(byte_result.error.code)
                  << " at " << byte_result.error.offset << '\n';
        ++g_failures;
        return;
    }
    traces_equal(whole, bytes, (std::string(label) + " byte-split").c_str());

    for (std::size_t cut = 1; cut < data.size(); ++cut) {
        Trace two;
        ParseResult result = run_chunks(data, {cut}, &two);
        if (!result.ok) {
            std::cerr << label << ": two-way cut " << cut << " failed at " << result.error.offset
                      << " " << error_code_name(result.error.code) << '\n';
            ++g_failures;
            continue;
        }
        if (!traces_equal(whole, two, (std::string(label) + " cut " + std::to_string(cut)).c_str()))
            break;
    }

    std::mt19937 rng(0xE7FF1234U);
    for (int trial = 0; trial < 24; ++trial) {
        std::vector<std::size_t> cuts;
        std::size_t position = 0;
        while (position < data.size()) {
            position += 1 + rng() % 37;
            if (position < data.size()) cuts.push_back(position);
        }
        Trace split;
        ParseResult result = run_chunks(data, cuts, &split);
        if (!result.ok) {
            std::cerr << label << ": random split trial " << trial << " failed at "
                      << result.error.offset << " " << error_code_name(result.error.code) << '\n';
            ++g_failures;
            continue;
        }
        traces_equal(whole, split, (std::string(label) + " random-split " + std::to_string(trial)).c_str());
    }
}

void expect_error(const Bytes& data, ErrorCode code, std::uint64_t offset, const char* label) {
    ParseResult whole = run_whole(data);
    CHECK(!whole.ok);
    CHECK_EQ(static_cast<int>(whole.error.code), static_cast<int>(code));
    CHECK_EQ(whole.error.offset, offset);

    ParseResult byte_split = run_byte_by_byte(data);
    CHECK(!byte_split.ok);
    if (static_cast<int>(byte_split.error.code) != static_cast<int>(code) ||
        byte_split.error.offset != offset) {
        std::cerr << "expect_error label=" << label << " expected code=" << static_cast<int>(code)
                  << " offset=" << offset << " but byte split got code="
                  << static_cast<int>(byte_split.error.code) << " offset="
                  << byte_split.error.offset << " message=" << byte_split.error.message << '\n';
        ++g_failures;
    } else {
        CHECK_EQ(static_cast<int>(byte_split.error.code), static_cast<int>(code));
        CHECK_EQ(byte_split.error.offset, offset);
    }
    (void)label;
}

Bytes build_comprehensive_stream() {
    std::vector<CacheSpec> cache = {
        {0, false, 10, ""},
        {1, true, 200, "call"},
        {0, true, 236, "reg"},
        {1, true, 238, "set_get_state"},
    };
    Bytes header = distribution_header(cache);

    Bytes huge_digits = {0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01};
    Bytes huge = big_integer(huge_digits, 0, true);
    Bytes trailing_bits = bit_binary({0xAB, 0xCD, 0xE0}, 4);
    Bytes irregular_list = list({small_integer(1), atom_utf8("x")}, trailing_bits);
    Bytes inner_map = map({{atom_utf8("k"), small_integer(7)},
                           {binary("value"), big_integer({0xFF, 0x01}, 0, false)}});

    Bytes payload = map({
        {atom_cache_ref(1), huge},
        {atom_cache_ref(2), irregular_list},
        {atom_cache_ref(3), tuple({atom_utf8("plain"), inner_map})},
        {atom_utf8("score"), new_float(2.5)},
        {small_integer(42), old_float("1.25000000000000000000e+00")},
    });
    Bytes distribution_stream = header;
    distribution_stream.insert(distribution_stream.end(), payload.begin(), payload.end());

    Bytes normal = versioned(tuple({
        atom_utf8("after"),
        list({binary("abc"), bit_binary({0x12, 0x34}, 7)}, nil_term()),
        map({{small_integer(1), small_integer(2)}, {atom_utf8("nested"), small_atom_utf8("ok")}}),
        big_integer({0x00}, 0, false),
    }));
    distribution_stream.insert(distribution_stream.end(), normal.begin(), normal.end());
    return distribution_stream;
}

void test_comprehensive_equivalence_and_semantics() {
    Bytes stream = build_comprehensive_stream();
    check_split_equivalence(stream, "comprehensive");

    Trace trace;
    ParseResult result = run_whole(stream, &trace);
    if (!result.ok) {
        std::cerr << "comprehensive parse failed: " << error_code_name(result.error.code) << ' '
                  << result.error.offset << ' ' << result.error.message << '\n';
        ++g_failures;
        return;
    }

    CHECK(find_record(trace, EventKind::DistributionHeaderStart) != nullptr);
    CHECK(find_record(trace, EventKind::DistributionHeaderEnd) != nullptr);
    CHECK_EQ(find_record(trace, EventKind::AtomCacheUpdate, 0)->index, 0U);
    CHECK_BYTES_EQ(find_record(trace, EventKind::AtomCacheUpdate, 1)->data, bytes_from_string("call"));
    CHECK_BYTES_EQ(find_record(trace, EventKind::AtomCacheUpdate, 2)->data, bytes_from_string("reg"));
    CHECK_BYTES_EQ(find_record(trace, EventKind::AtomCacheUpdate, 3)->data,
                   bytes_from_string("set_get_state"));
    CHECK_EQ(find_record(trace, EventKind::AtomCacheRef, 0)->index, 1U);
    CHECK_BYTES_EQ(find_record(trace, EventKind::AtomCacheRef, 0)->data, bytes_from_string("call"));
    CHECK_BYTES_EQ(find_record(trace, EventKind::AtomCacheRef, 1)->data, bytes_from_string("reg"));
    CHECK_BYTES_EQ(find_record(trace, EventKind::AtomCacheRef, 2)->data,
                   bytes_from_string("set_get_state"));

    const Record* first_map = find_record(trace, EventKind::MapBegin, 0);
    CHECK(first_map != nullptr);
    CHECK_EQ(first_map->count, 5U);
    CHECK(find_record(trace, EventKind::ListBegin) != nullptr);
    CHECK(find_record(trace, EventKind::ListTail) != nullptr);
    const Record* irregular_list_end = find_record(trace, EventKind::ListEnd, 0);
    CHECK(irregular_list_end != nullptr);

    const Record* bit_end = find_record(trace, EventKind::BitBinaryEnd, 0);
    CHECK(bit_end != nullptr);
    CHECK_EQ(bit_end->trailing_bits, 4U);
    CHECK_BYTES_EQ(bit_end->data, Bytes({0xAB, 0xCD, 0xE0}));

    const Record* large_big_end = find_record(trace, EventKind::BigIntegerEnd, 0);
    CHECK(large_big_end != nullptr);
    CHECK_EQ(large_big_end->count, 8U);
    CHECK_BYTES_EQ(large_big_end->data,
                   Bytes({0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01}));

    const Record* float_record = find_record(trace, EventKind::Float, 1);
    CHECK(float_record != nullptr);
    double float_value = 0.0;
    std::uint64_t bits = float_record->float_bits;
    std::memcpy(&float_value, &bits, sizeof(float_value));
    CHECK(std::fabs(float_value - 1.25) < 1e-12);

    CHECK(find_record(trace, EventKind::DocumentEnd, 1) != nullptr);
}

void test_individual_constructs() {
    std::vector<Bytes> fixtures = {
        versioned(small_integer(200)),
        versioned(integer(-123456)),
        versioned(new_float(-0.5)),
        versioned(atom_utf8("hello-world")),
        versioned(small_atom_utf8("ok")),
        versioned(tuple({small_integer(1), atom_utf8("a"), new_float(1.5)})),
        versioned(list({small_integer(1), small_integer(2)}, atom_utf8("tail"))),
        versioned(list({}, nil_term())),
        versioned(map({{atom_utf8("a"), small_integer(1)}, {atom_utf8("b"), binary("x")}})),
        versioned(binary("0123456789")),
        versioned(bit_binary({0x01, 0x23}, 1)),
        versioned(big_integer({0xFF, 0xFF, 0xFF, 0x7F}, 0, false)),
        versioned(big_integer({0x01}, 1, true)),
    };
    for (std::size_t i = 0; i < fixtures.size(); ++i) {
        check_split_equivalence(fixtures[i], ("fixture-" + std::to_string(i)).c_str());
    }
}

void test_official_distribution_example() {
    std::vector<CacheSpec> cache = {
        {4, false, 10, ""},
        {0, false, 5, ""},
        {1, true, 236, "reg"},
        {0, true, 9, "call"},
        {1, true, 238, "set_get_state"},
    };
    Bytes header = distribution_header(cache);
    const Bytes expected_header = {
        131, 68, 5, 4, 137, 9, 10, 5, 236, 3, 'r', 'e', 'g',
        9, 4, 'c', 'a', 'l', 'l', 238, 13, 's', 'e', 't', '_',
        'g', 'e', 't', '_', 's', 't', 'a', 't', 'e'};
    CHECK(header == expected_header);

    Bytes payload = tuple({
        atom_cache_ref(0), atom_cache_ref(1), atom_cache_ref(2),
        atom_cache_ref(3), atom_cache_ref(4),
    });
    Bytes stream = header;
    stream.insert(stream.end(), payload.begin(), payload.end());
    check_split_equivalence(stream, "official-distribution");

    Trace trace;
    ParseResult result = run_whole(stream, &trace);
    CHECK(result.ok);
    CHECK_BYTES_EQ(find_record(trace, EventKind::AtomCacheRef, 2)->data, bytes_from_string("reg"));
    CHECK_BYTES_EQ(find_record(trace, EventKind::AtomCacheRef, 3)->data, bytes_from_string("call"));
    CHECK_BYTES_EQ(find_record(trace, EventKind::AtomCacheRef, 4)->data,
                   bytes_from_string("set_get_state"));
}

void test_error_offsets() {
    expect_error(Bytes{130, TAG_SMALL_INTEGER, 1}, ErrorCode::UnsupportedVersion, 0, "bad-version");
    expect_error(Bytes{131, 100, 0}, ErrorCode::Truncated, 3, "atom-length-truncated");
    expect_error(Bytes{131, TAG_BINARY, 0, 0, 0, 5, 'a'}, ErrorCode::Truncated, 7,
                 "binary-truncated");
    expect_error(Bytes{131, TAG_ATOM_CACHE_REF, 0}, ErrorCode::UnknownAtomCacheReference, 2,
                 "global-ref");

    const Bytes bad_bit_zero{131, TAG_BIT_BINARY, 0, 0, 0, 1, 0, 0xAA};
    expect_error(bad_bit_zero, ErrorCode::InvalidBitWidth, 6, "bit-zero");
    const Bytes bad_bit_nine{131, TAG_BIT_BINARY, 0, 0, 0, 1, 9, 0xAA};
    expect_error(bad_bit_nine, ErrorCode::InvalidBitWidth, 6, "bit-nine");

    const Bytes bad_utf8_long{131, TAG_ATOM_UTF8, 0, 2, 0xFF, 0xFE};
    expect_error(bad_utf8_long, ErrorCode::InvalidAtomEncoding, 4, "bad-utf8");
    const Bytes bad_utf8_small{131, TAG_SMALL_ATOM_UTF8, 1, 0xFF};
    expect_error(bad_utf8_small, ErrorCode::InvalidAtomEncoding, 3, "bad-small-utf8");

    std::vector<CacheSpec> cache = {{0, true, 1, "a"}, {0, true, 2, "b"}};
    Bytes header = distribution_header(cache);
    Bytes undefined_ref = header;
    undefined_ref.push_back(TAG_ATOM_CACHE_REF);
    undefined_ref.push_back(2);
    expect_error(undefined_ref, ErrorCode::UnknownAtomCacheReference, header.size() + 1,
                 "header-ref-out-of-range");

    Bytes bad_tag{131, 200};
    expect_error(bad_tag, ErrorCode::InvalidTag, 1, "unknown-tag");
}

void test_random_bytes_do_not_crash() {
    std::mt19937 rng(0xCAFEBABEU);
    for (int trial = 0; trial < 3000; ++trial) {
        Bytes data(static_cast<std::size_t>(rng() % 160));
        for (std::uint8_t& byte : data) byte = static_cast<std::uint8_t>(rng() & 0xFFU);
        Trace trace;
        ParseResult result = run_byte_by_byte(data, &trace);
        if (!result.ok && result.error.code == ErrorCode::Ok) {
            std::cerr << "random trial " << trial << " returned invalid error\n";
            ++g_failures;
        }
    }
}

} // namespace

int main() {
    test_individual_constructs();
    test_official_distribution_example();
    test_comprehensive_equivalence_and_semantics();
    test_error_offsets();
    test_random_bytes_do_not_crash();

    if (g_failures == 0) {
        std::cout << "All ETF stream tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " ETF stream test failure(s).\n";
    return 1;
}
