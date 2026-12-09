#include "stdf4/stdf4.hpp"
#include "stdf4/station.hpp"
#include "stdf4/fast.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

using namespace stdf4;

namespace {

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at %d: %s\n", line, expression);
        std::abort();
    }
}

#define CHECK(condition) check(static_cast<bool>(condition), #condition, __LINE__)
#define CHECK_NEAR(actual, expected, tolerance) \
    check(std::abs(static_cast<double>(actual) - static_cast<double>(expected)) <= (tolerance), \
          #actual " ~= " #expected, __LINE__)

std::string hex_bytes(const std::vector<std::uint8_t>& bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (std::uint8_t byte : bytes) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0x0F]);
    }
    return result;
}

std::string format_double(double value) {
    std::ostringstream stream;
    stream << std::setprecision(17) << value;
    return stream.str();
}

std::string quote_string(const std::string& value) {
    std::string result = "\"";
    for (char ch : value) {
        if (ch == '"' || ch == '\\') result.push_back('\\');
        result.push_back(ch);
    }
    result.push_back('"');
    return result;
}

std::string format_value(const FieldValue& value) {
    std::string result = data_type_name(value.type);
    result += ':';
    switch (value.type) {
        case DataType::ZeroBytes:
            return result + "<empty>";
        case DataType::U1:
        case DataType::U2:
        case DataType::U4:
        case DataType::U8:
        case DataType::Nibble:
            return result + std::to_string(value.uinteger);
        case DataType::I1:
        case DataType::I2:
        case DataType::I4:
        case DataType::I8:
            return result + std::to_string(value.sinteger);
        case DataType::R4:
        case DataType::R8:
            return result + format_double(value.real);
        case DataType::FixedChar:
        case DataType::VariableChar:
        case DataType::LongVariableChar:
            return result + quote_string(value.text);
        case DataType::Binary:
        case DataType::VariableBytes:
            return result + hex_bytes(value.bytes);
        case DataType::BitFieldD:
            result += "count=" + std::to_string(value.bits.bit_count) +
                      ";packed=" + hex_bytes(value.bits.packed);
            return result;
        case DataType::NibbleArray: {
            result += '[';
            for (std::size_t i = 0; i < value.nibbles.nibbles.size(); ++i) {
                if (i) result += ',';
                result += std::to_string(value.nibbles.nibbles[i]);
            }
            result += ']';
            return result;
        }
        case DataType::U1Array:
        case DataType::U2Array:
        case DataType::U4Array:
        case DataType::U8Array: {
            result += '[';
            for (std::size_t i = 0; i < value.integers.size(); ++i) {
                if (i) result += ',';
                result += std::to_string(value.integers[i]);
            }
            result += ']';
            return result;
        }
        case DataType::I1Array:
        case DataType::I2Array:
        case DataType::I4Array:
        case DataType::I8Array: {
            result += '[';
            for (std::size_t i = 0; i < value.signed_integers.size(); ++i) {
                if (i) result += ',';
                result += std::to_string(value.signed_integers[i]);
            }
            result += ']';
            return result;
        }
        case DataType::R4Array:
        case DataType::R8Array: {
            result += '[';
            for (std::size_t i = 0; i < value.reals.size(); ++i) {
                if (i) result += ',';
                result += format_double(value.reals[i]);
            }
            result += ']';
            return result;
        }
        case DataType::StringArray: {
            result += '[';
            for (std::size_t i = 0; i < value.strings.size(); ++i) {
                if (i) result += ',';
                result += quote_string(value.strings[i]);
            }
            result += ']';
            return result;
        }
        case DataType::VariantArray: {
            result += '[';
            for (std::size_t i = 0; i < value.variants.size(); ++i) {
                const VariantElement& element = value.variants[i];
                if (i) result += ';';
                result += "{code=" + std::to_string(element.type_code) +
                          ",code_offset=" + std::to_string(element.code_offset) +
                          ",value_offset=" + std::to_string(element.value_offset) +
                          ',' + format_value(element.value) + '}';
            }
            result += ']';
            return result;
        }
        default:
            return result + "<unknown>";
    }
}

std::string format_field(const FieldEvent& field) {
    std::ostringstream stream;
    stream << field.field_index << ':' << field.name << '@' << field.offset
           << '+' << field.encoded_size << '=' << format_value(field.value);
    return stream.str();
}

std::string format_record(const Record& record) {
    std::ostringstream stream;
    stream << record.name << " key=" << static_cast<int>(record.header.type) << ','
           << static_cast<int>(record.header.subtype) << " offset=" << record.header.offset
           << " body=" << record.header.body_offset << " end=" << record.header.end_offset
           << " len=" << record.header.length;
    if (record.has_head_num) stream << " head=" << static_cast<int>(record.head_num);
    if (record.has_site_num) stream << " site=" << static_cast<int>(record.site_num);
    if (record.has_site_group) stream << " group=" << static_cast<int>(record.site_group);
    for (const FieldEvent& field : record.fields) {
        stream << " | " << format_field(field);
    }
    return stream.str();
}

struct Collector : EventListener {
    std::vector<Record> records;
    std::vector<FieldEvent> fields;
    std::vector<std::string> trace;
    std::size_t field_calls = 0;

    void on_field(const FieldEvent& field) override {
        ++field_calls;
        fields.push_back(field);
    }

    void on_record(const Record& record) override {
        records.push_back(record);
        trace.push_back(format_record(record));
    }
};

class Writer {
public:
    explicit Writer(Endian endian = Endian::Little) : endian_(endian) {}

    void u8(std::uint8_t value) { data_.push_back(value); }

    void u16(std::uint16_t value) {
        if (endian_ == Endian::Big) {
            data_.push_back(static_cast<std::uint8_t>(value >> 8));
            data_.push_back(static_cast<std::uint8_t>(value & 0xFF));
        } else {
            data_.push_back(static_cast<std::uint8_t>(value & 0xFF));
            data_.push_back(static_cast<std::uint8_t>(value >> 8));
        }
    }

    void u32(std::uint32_t value) {
        if (endian_ == Endian::Big) {
            for (int shift = 24; shift >= 0; shift -= 8) {
                data_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
            }
        } else {
            for (int shift = 0; shift < 32; shift += 8) {
                data_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
            }
        }
    }

    void i16(std::int16_t value) { u16(static_cast<std::uint16_t>(value)); }

    void f32(float value) {
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        u32(bits);
    }

    void f64(double value) {
        std::uint64_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        if (endian_ == Endian::Big) {
            for (int shift = 56; shift >= 0; shift -= 8) {
                data_.push_back(static_cast<std::uint8_t>((bits >> shift) & 0xFF));
            }
        } else {
            for (int shift = 0; shift < 64; shift += 8) {
                data_.push_back(static_cast<std::uint8_t>((bits >> shift) & 0xFF));
            }
        }
    }

    void c_n(const std::string& value) {
        CHECK(value.size() <= 255);
        u8(static_cast<std::uint8_t>(value.size()));
        data_.insert(data_.end(), value.begin(), value.end());
    }

    void fixed_char(const std::string& value) {
        data_.insert(data_.end(), value.begin(), value.end());
    }

    void bytes(const std::vector<std::uint8_t>& value) {
        data_.insert(data_.end(), value.begin(), value.end());
    }

    const std::vector<std::uint8_t>& data() const noexcept { return data_; }

private:
    Endian endian_;
    std::vector<std::uint8_t> data_;
};

class StreamBuilder {
public:
    explicit StreamBuilder(Endian endian) : endian_(endian) {}

    void append_record(std::uint8_t type, std::uint8_t subtype,
                       const std::vector<std::uint8_t>& body) {
        Writer header(endian_);
        header.u16(static_cast<std::uint16_t>(body.size()));
        header.u8(type);
        header.u8(subtype);
        stream_.insert(stream_.end(), header.data().begin(), header.data().end());
        stream_.insert(stream_.end(), body.begin(), body.end());
    }

    const std::vector<std::uint8_t>& data() const noexcept { return stream_; }

private:
    Endian endian_;
    std::vector<std::uint8_t> stream_;
};

std::vector<std::uint8_t> build_canonical_stream(Endian endian) {
    StreamBuilder stream(endian);

    {
        Writer w(endian);
        w.u8(endian == Endian::Big ? 1 : 2);
        w.u8(4);
        stream.append_record(0, 10, w.data());
    }

    {
        Writer w(endian);
        w.u16(13);
        w.u8(0);
        w.u8(1); w.u8(255);
        w.u8(2); w.u16(0x1234);
        w.u8(3); w.u32(0x12345678u);
        w.u8(4); w.u8(static_cast<std::uint8_t>(-1));
        w.u8(5); w.u16(static_cast<std::uint16_t>(-2));
        w.u8(6); w.u32(static_cast<std::uint32_t>(-3));
        w.u8(7); w.f32(1.5f);
        w.u8(8); w.f64(3.25);
        w.u8(10); w.c_n("GDR");
        w.u8(11); w.u8(3); w.u8(1); w.u8(2); w.u8(3);
        w.u8(12); w.u16(12); w.u8(0xFF); w.u8(0x0F);
        w.u8(13); w.u8(0x0C);
        stream.append_record(50, 10, w.data());
    }

    {
        Writer w(endian);
        w.u32(1000);
        w.u32(1700000000u);
        w.u8(1);
        w.fixed_char("P");
        w.fixed_char("N");
        w.fixed_char("P");
        w.u16(10);
        w.fixed_char("A");
        w.c_n("LOT-001");
        w.c_n("PRODUCT-X");
        w.c_n("NODE-7");
        w.c_n("TESTER-TYPE");
        w.c_n("JOB-MAIN");
        w.c_n("REV-3");
        w.c_n("SUBLOT-9");
        w.c_n("OPERATOR");
        w.c_n("PROD");
        w.c_n("V4.2");
        w.c_n("TEST-CODE");
        w.f32(25.0f);
        w.c_n("user text");
        w.c_n("aux.dat");
        w.c_n("BGA");
        w.c_n("FAMILY");
        w.c_n("2026-12-10");
        w.c_n("FAB");
        w.c_n("FLOOR-1");
        w.c_n("PROC-A");
        w.c_n("12");
        w.c_n("SPEC-NAM");
        w.c_n("SPEC-1");
        w.c_n("FLOW");
        w.c_n("SETUP");
        w.c_n("DSRC");
        w.c_n("DUT-REV");
        stream.append_record(1, 10, w.data());
    }

    {
        Writer w(endian);
        w.u8(1); w.u8(0); w.u32(1001); w.c_n("WAFER-A1");
        stream.append_record(2, 10, w.data());
    }
    {
        Writer w(endian);
        w.u8(2); w.u8(1); w.u32(1002); w.c_n("WAFER-B2");
        stream.append_record(2, 10, w.data());
    }

    {
        Writer w(endian);
        w.u8(1); w.u8(0);
        stream.append_record(5, 10, w.data());
    }
    {
        Writer w(endian);
        w.u8(1); w.u8(0); w.u32(1001);
        w.u8(0x00); w.u8(0x00);
        w.f32(1.25f);
        w.c_n("VDD");
        w.c_n("");
        w.u8(0x00);  // OPT_FLAG
        w.u8(0);     // RES_SCAL
        w.u8(static_cast<std::uint8_t>(-2));  // LLM_SCAL
        w.u8(static_cast<std::uint8_t>(-2));  // HLM_SCAL
        w.f32(1.0f);
        w.f32(2.0f);
        w.c_n("V");
        w.c_n("%.3f");
        w.c_n("");
        w.c_n("");
        w.f32(0.9f);
        w.f32(2.1f);
        stream.append_record(15, 10, w.data());
    }

    {
        Writer w(endian);
        w.u8(2);
        w.u8(1);
        stream.append_record(5, 10, w.data());
    }

    auto write_ptr = [](Writer& w, std::uint8_t head, std::uint8_t site,
                         std::uint32_t test_number, float result, float low,
                         float high, const std::string& text) {
            w.u8(head);
            w.u8(site);
            w.u32(test_number);
            w.u8(0x00);
            w.u8(0x00);
            w.f32(result);
            w.c_n(text);
            w.c_n("");
            w.u8(0x00);
            w.u8(0);
            w.u8(static_cast<std::uint8_t>(-2));
            w.u8(static_cast<std::uint8_t>(-2));
            w.f32(low);
            w.f32(high);
            w.c_n("V");
            w.c_n("%.3f");
            w.c_n("");
            w.c_n("");
            w.f32(low - 0.1f);
            w.f32(high + 0.1f);
        };

    {
        Writer w(endian);
        write_ptr(w, 2, 1, 1002, 3.5f, 0.0f, 3.0f, "SITE2-V");
        stream.append_record(15, 10, w.data());
    }

    {
        Writer w(endian);
        w.u32(2001);
        w.u8(1);
        w.u8(0);
        w.u8(0x00);
        w.u8(0x00);
        w.u16(4);
        w.u16(2);
        w.u8(0x21);  // nibbles [1, 2]
        w.u8(0xF3);  // nibbles [3, 15]
        w.f32(10.5f);
        w.f32(20.25f);
        w.c_n("MULTI-PIN");
        w.c_n("");
        w.u8(0x00);
        w.u8(0);
        w.u8(static_cast<std::uint8_t>(-1));
        w.u8(static_cast<std::uint8_t>(-1));
        w.f32(0.0f);
        w.f32(100.0f);
        w.f32(1.0f);
        w.f32(2.0f);
        w.u8(0);
        w.c_n("mA");
        w.c_n("%.2f");
        w.c_n("");
        w.c_n("");
        w.f32(0.0f);
        w.f32(100.0f);
        stream.append_record(15, 15, w.data());
    }

    {
        Writer w(endian);
        w.u8(1);
        w.u8(0);
        w.u8(0x00);  // PART_FLG: pass
        w.u16(2);
        w.u16(1);
        w.u16(1);
        w.i16(10);
        w.i16(-20);
        w.u32(123);
        w.c_n("DIE-A-0001");
        w.c_n("");
        w.u8(2);
        w.u8(0xA5);
        w.u8(0x5A);
        stream.append_record(5, 20, w.data());
    }

    {
        Writer w(endian);
        write_ptr(w, 2, 1, 1003, 4.25f, 0.0f, 3.0f, "SITE2-LATE");
        stream.append_record(15, 10, w.data());
    }

    {
        Writer w(endian);
        w.u8(2);
        w.u8(1);
        w.u8(0x08);  // PART_FAILED
        w.u16(3);
        w.u16(2);
        w.u16(2);
        w.i16(-7);
        w.i16(42);
        w.u32(456);
        w.c_n("DIE-B-0002");
        w.c_n("failed coordinate");
        w.u8(0);
        stream.append_record(5, 20, w.data());
    }

    {
        Writer w(endian);
        w.u8(1);
        w.u8(0);
        w.u32(2000);
        w.u32(1);
        w.u32(0);
        w.u32(1);
        w.u32(1);
        w.u32(1);
        w.c_n("WAFER-A1");
        w.c_n("FAB-W1");
        w.c_n("FRAME-1");
        w.c_n("MASK-1");
        w.c_n("");
        w.c_n("");
        stream.append_record(2, 20, w.data());
    }

    {
        Writer w(endian);
        w.u8(2);
        w.u8(1);
        w.u32(2001);
        w.u32(1);
        w.u32(0);
        w.u32(1);
        w.u32(0);
        w.u32(0);
        w.c_n("WAFER-B2");
        w.c_n("FAB-W2");
        w.c_n("FRAME-2");
        w.c_n("MASK-2");
        w.c_n("");
        w.c_n("");
        stream.append_record(2, 20, w.data());
    }

    return stream.data();
}

Collector run_once(const std::vector<std::uint8_t>& bytes, Options options = {}) {
    Collector collector;
    Parser parser(collector, options);
    CHECK(parser.feed(bytes.data(), bytes.size()) == FeedStatus::Ok);
    const FeedStatus finish_status = parser.finish();
    if (finish_status != FeedStatus::Ok) {
        const ParseError& error = parser.error();
        std::fprintf(stderr, "run_once parse error: %s offset=%llu message=%s\n",
                     error.category.c_str(),
                     static_cast<unsigned long long>(error.offset),
                     error.message.c_str());
        std::abort();
    }
    CHECK(!parser.has_error());
    return collector;
}

Collector run_fixed_chunks(const std::vector<std::uint8_t>& bytes, std::size_t chunk_size,
                           Options options = {}) {
    Collector collector;
    Parser parser(collector, options);
    for (std::size_t begin = 0; begin < bytes.size(); begin += chunk_size) {
        const std::size_t count = std::min(chunk_size, bytes.size() - begin);
        CHECK(parser.feed(bytes.data() + begin, count) == FeedStatus::Ok);
    }
    CHECK(parser.finish() == FeedStatus::Ok);
    CHECK(!parser.has_error());
    return collector;
}

struct Lcg {
    std::uint64_t state;

    std::size_t next(std::size_t limit) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::size_t>((state >> 32) % limit);
    }
};

Collector run_random_chunks(const std::vector<std::uint8_t>& bytes, std::uint64_t seed) {
    Collector collector;
    Parser parser(collector);
    Lcg rng{seed};
    std::size_t begin = 0;
    while (begin < bytes.size()) {
        const std::size_t chunk_size = 1 + rng.next(128);
        const std::size_t count = std::min(chunk_size, bytes.size() - begin);
        CHECK(parser.feed(bytes.data() + begin, count) == FeedStatus::Ok);
        begin += count;
    }
    CHECK(parser.finish() == FeedStatus::Ok);
    CHECK(!parser.has_error());
    return collector;
}

ParseError expect_error(const std::vector<std::uint8_t>& bytes, Options options = {},
                       std::size_t chunk_size = 0) {
    Collector collector;
    Parser parser(collector, options);
    if (chunk_size == 0) {
        parser.feed(bytes.data(), bytes.size());
    } else {
        for (std::size_t begin = 0; begin < bytes.size(); begin += chunk_size) {
            const std::size_t count = std::min(chunk_size, bytes.size() - begin);
            parser.feed(bytes.data() + begin, count);
        }
    }
    parser.finish();
    CHECK(parser.has_error());
    return parser.error();
}

void expect_trace_equal(const Collector& expected, const Collector& actual) {
    if (expected.trace.size() != actual.trace.size()) {
        std::fprintf(stderr, "trace record count mismatch: %zu vs %zu\n",
                     expected.trace.size(), actual.trace.size());
        std::abort();
    }
    for (std::size_t i = 0; i < expected.trace.size(); ++i) {
        if (expected.trace[i] != actual.trace[i]) {
            std::fprintf(stderr, "trace mismatch at record %zu\n--- one-shot ---\n%s\n--- chunked ---\n%s\n",
                         i, expected.trace[i].c_str(), actual.trace[i].c_str());
            std::abort();
        }
    }
}

void test_canonical_stream(Endian endian) {
    const std::vector<std::uint8_t> stream = build_canonical_stream(endian);
    const Collector baseline = run_once(stream);

    const std::vector<std::string> expected_names = {
        "FAR", "GDR", "MIR", "WIR", "WIR", "PIR", "PTR", "PIR", "PTR",
        "MPR", "PRR", "PTR", "PRR", "WRR", "WRR"};
    CHECK(baseline.records.size() == expected_names.size());
    for (std::size_t i = 0; i < expected_names.size(); ++i) {
        CHECK(baseline.records[i].name == expected_names[i]);
    }
    CHECK(baseline.field_calls > 100);
    CHECK(baseline.fields.size() == baseline.field_calls);

    for (std::size_t chunk = 1; chunk <= stream.size(); ++chunk) {
        const Collector chunked = run_fixed_chunks(stream, chunk);
        expect_trace_equal(baseline, chunked);
    }
    for (std::uint64_t seed = 1; seed <= 64; ++seed) {
        const Collector chunked = run_random_chunks(stream, seed * 2654435761u);
        expect_trace_equal(baseline, chunked);
    }

    const Record& far = baseline.records[0];
    CHECK(far.endian == endian);
    CHECK(far.fields[0].value.uinteger == (endian == Endian::Big ? 1u : 2u));
    CHECK(far.fields[1].value.uinteger == 4u);

    const Record& gdr = baseline.records[1];
    const FieldEvent* variants_field = find_field(gdr, "GEN_DATA");
    CHECK(variants_field != nullptr);
    CHECK(variants_field->type == DataType::VariantArray);
    const auto& variants = variants_field->value.variants;
    CHECK(variants.size() == 13);
    CHECK(variants[0].type_code == 0);
    CHECK(variants[0].value.type == DataType::ZeroBytes);
    CHECK(variants[0].code_offset == 12);
    CHECK(variants[1].value.uinteger == 255);
    CHECK(variants[2].value.uinteger == 0x1234);
    CHECK(variants[3].value.uinteger == 0x12345678u);
    CHECK(variants[4].value.sinteger == -1);
    CHECK(variants[5].value.sinteger == -2);
    CHECK(variants[6].value.sinteger == -3);
    CHECK_NEAR(variants[7].value.real, 1.5, 1e-7);
    CHECK_NEAR(variants[8].value.real, 3.25, 1e-12);
    CHECK(variants[9].value.text == "GDR");
    const std::vector<std::uint8_t> expected_variant_bytes{1, 2, 3};
    CHECK(variants[10].value.bytes == expected_variant_bytes);
    CHECK(variants[11].value.bits.bit_count == 12);
    const std::vector<std::uint8_t> expected_bits{0xFF, 0x0F};
    CHECK(variants[11].value.bits.packed == expected_bits);
    CHECK(variants[12].type_code == 13);
    CHECK(variants[12].value.uinteger == 12);
    CHECK(variants[12].code_offset == 62);
    CHECK(variants[12].value_offset == 63);

    const Record& mir = baseline.records[2];
    CHECK(find_field(mir, "LOT_ID")->value.text == "LOT-001");
    CHECK(find_field(mir, "PART_TYP")->value.text == "PRODUCT-X");
    CHECK_NEAR(find_field(mir, "TST_TEMP")->value.real, 25.0, 1e-6);

    const Record& wir1 = baseline.records[3];
    CHECK(wir1.has_head_num && wir1.head_num == 1);
    CHECK(wir1.has_site_group && wir1.site_group == 0);
    CHECK(find_field(wir1, "WAFER_ID")->value.text == "WAFER-A1");
    const Record& wir2 = baseline.records[4];
    CHECK(wir2.head_num == 2 && wir2.site_group == 1);
    CHECK(find_field(wir2, "WAFER_ID")->value.text == "WAFER-B2");

    const Record& pir1 = baseline.records[5];
    CHECK(pir1.header.offset == baseline.records[4].header.end_offset);
    CHECK(pir1.head_num == 1 && pir1.site_num == 0);

    const Record& ptr1 = baseline.records[6];
    CHECK(ptr1.head_num == 1 && ptr1.site_num == 0);
    CHECK(find_field(ptr1, "TEST_NUM")->value.uinteger == 1001);
    CHECK_NEAR(find_field(ptr1, "RESULT")->value.real, 1.25, 1e-7);
    CHECK(find_field(ptr1, "UNITS")->value.text == "V");

    const Record& pir2 = baseline.records[7];
    CHECK(pir2.head_num == 2 && pir2.site_num == 1);
    const Record& mpr = baseline.records[9];
    CHECK(mpr.head_num == 1 && mpr.site_num == 0);
    CHECK(find_field(mpr, "RTN_ICNT")->value.uinteger == 4);
    const FieldEvent* status = find_field(mpr, "RTN_STAT");
    CHECK(status->type == DataType::NibbleArray);
    const std::vector<std::uint8_t> expected_nibbles{1, 2, 3, 15};
    CHECK(status->value.nibbles.nibbles == expected_nibbles);
    const FieldEvent* results = find_field(mpr, "RTN_RSLT");
    CHECK(results->value.reals.size() == 2);
    CHECK_NEAR(results->value.reals[0], 10.5, 1e-6);
    CHECK_NEAR(results->value.reals[1], 20.25, 1e-6);

    const Record& prr1 = baseline.records[10];
    CHECK(prr1.head_num == 1 && prr1.site_num == 0);
    CHECK(find_field(prr1, "PART_ID")->value.text == "DIE-A-0001");
    CHECK(find_field(prr1, "HARD_BIN")->value.uinteger == 1);
    CHECK(find_field(prr1, "X_COORD")->value.sinteger == 10);
    CHECK(find_field(prr1, "Y_COORD")->value.sinteger == -20);
    const std::vector<std::uint8_t> expected_part_fix{0xA5, 0x5A};
    CHECK(find_field(prr1, "PART_FIX")->value.bytes == expected_part_fix);

    const Record& prr2 = baseline.records[12];
    CHECK(prr2.head_num == 2 && prr2.site_num == 1);
    CHECK(find_field(prr2, "PART_ID")->value.text == "DIE-B-0002");
    CHECK(find_field(prr2, "PART_FLG")->value.bytes[0] == 0x08);

    const Record& wrr1 = baseline.records[13];
    CHECK(find_field(wrr1, "WAFER_ID")->value.text == "WAFER-A1");
    CHECK(find_field(wrr1, "GOOD_CNT")->value.uinteger == 1);
    const Record& wrr2 = baseline.records[14];
    CHECK(find_field(wrr2, "GOOD_CNT")->value.uinteger == 0);

    std::vector<PartVerdict> verdicts;
    StationTracker tracker([&](const PartVerdict& verdict) { verdicts.push_back(verdict); });
    for (const Record& record : baseline.records) tracker.observe(record);
    CHECK(verdicts.size() == 2);
    const StationKey key_site_1{1, 0};
    const StationKey key_site_2{2, 1};
    CHECK(verdicts[0].key == key_site_1);
    CHECK(verdicts[0].part_id == "DIE-A-0001");
    CHECK(verdicts[0].passed);
    CHECK(verdicts[0].start_offset == pir1.header.offset);
    CHECK(verdicts[0].result_offset == prr1.header.offset);
    CHECK(verdicts[1].key == key_site_2);
    CHECK(verdicts[1].part_id == "DIE-B-0002");
    CHECK(!verdicts[1].passed);
    CHECK(verdicts[1].hard_bin == 2);
    CHECK(tracker.counts().at(StationKey{1, 0}).passed == 1);
    CHECK(tracker.counts().at(StationKey{2, 1}).failed == 1);
    CHECK(tracker.wafers().at(StationKey{1, 0}).wafer_id == "WAFER-A1");
    CHECK(tracker.wafers().at(StationKey{2, 1}).good_count == 0);
}

std::vector<std::uint8_t> raw_bytes(std::initializer_list<unsigned char> values) {
    return std::vector<std::uint8_t>(values.begin(), values.end());
}

void test_error_cases() {
    ParseError error = expect_error({});
    CHECK(error.code == ErrorCode::TruncatedStream);
    CHECK(error.offset == 0);
    CHECK(error.category == "truncated_stream");

    error = expect_error(raw_bytes({0x02}));
    CHECK(error.code == ErrorCode::TruncatedStream);
    CHECK(error.offset == 1);

    error = expect_error(raw_bytes({0x02, 0x00, 0x00, 0x0A}));
    CHECK(error.code == ErrorCode::TruncatedStream);
    CHECK(error.offset == 4);

    error = expect_error(raw_bytes({0x0A, 0x00, 0x00, 0x0A, 0x02, 0x04, 0x00}));
    CHECK(error.code == ErrorCode::TruncatedStream);
    CHECK(error.offset == 7);

    const std::vector<std::uint8_t> bad_type =
        raw_bytes({0x02, 0x00, 0x09, 0x0A, 0x02, 0x04});
    error = expect_error(bad_type);
    CHECK(error.code == ErrorCode::InvalidFirstRecord);
    CHECK(error.offset == 2);
    CHECK(error.category == "invalid_first_record");
    for (std::size_t chunk : {1u, 2u, 3u, 5u}) {
        const ParseError chunked = expect_error(bad_type, Options{}, chunk);
        CHECK(chunked.code == error.code);
        CHECK(chunked.offset == error.offset);
        CHECK(chunked.category == error.category);
    }

    const std::vector<std::uint8_t> bad_subtype =
        raw_bytes({0x02, 0x00, 0x00, 0x0B, 0x02, 0x04});
    error = expect_error(bad_subtype);
    CHECK(error.code == ErrorCode::InvalidFirstRecord);
    CHECK(error.offset == 3);

    const std::vector<std::uint8_t> bad_cpu =
        raw_bytes({0x02, 0x00, 0x00, 0x0A, 0x7F, 0x04});
    error = expect_error(bad_cpu);
    CHECK(error.code == ErrorCode::UnknownByteOrder);
    CHECK(error.offset == 4);
    CHECK(error.category == "unknown_processor_byte_order");
    for (std::size_t chunk : {1u, 2u, 4u, 5u}) {
        const ParseError chunked = expect_error(bad_cpu, Options{}, chunk);
        CHECK(chunked.code == error.code);
        CHECK(chunked.offset == error.offset);
    }

    const std::vector<std::uint8_t> bad_version =
        raw_bytes({0x02, 0x00, 0x00, 0x0A, 0x02, 0x03});
    error = expect_error(bad_version);
    CHECK(error.code == ErrorCode::InvalidFirstRecord);
    CHECK(error.offset == 5);
    Collector lenient;
    Parser lenient_parser(lenient, Options{false, false});
    CHECK(lenient_parser.feed(bad_version.data(), bad_version.size()) == FeedStatus::Ok);
    CHECK(lenient_parser.finish() == FeedStatus::Ok);
    CHECK(lenient.records.size() == 1);

    const std::vector<std::uint8_t> far_trailing =
        raw_bytes({0x03, 0x00, 0x00, 0x0A, 0x02, 0x04, 0xAA});
    error = expect_error(far_trailing);
    CHECK(error.code == ErrorCode::RecordLengthMismatch);
    CHECK(error.offset == 6);
    CHECK(error.category == "record_length_mismatch");

    const std::vector<std::uint8_t> bad_variant = raw_bytes({
        0x02, 0x00, 0x00, 0x0A, 0x02, 0x04,
        0x03, 0x00, 0x32, 0x0A,
        0x01, 0x00,
        0x55});
    error = expect_error(bad_variant);
    CHECK(error.code == ErrorCode::InvalidVariantType);
    CHECK(error.offset == 12);
    CHECK(error.category == "invalid_variant_type_code");
    for (std::size_t chunk : {1u, 6u, 11u, 12u, 13u}) {
        const ParseError chunked = expect_error(bad_variant, Options{}, chunk);
        CHECK(chunked.code == error.code);
        CHECK(chunked.offset == error.offset);
        CHECK(chunked.category == error.category);
    }

    const std::vector<std::uint8_t> variant_length_overrun = raw_bytes({
        0x02, 0x00, 0x00, 0x0A, 0x02, 0x04,
        0x06, 0x00, 0x32, 0x0A,
        0x01, 0x00,
        0x0A,
        200,
        'A', 'B'});
    error = expect_error(variant_length_overrun);
    CHECK(error.code == ErrorCode::RecordLengthMismatch);
    CHECK(error.offset == 14);

    const std::vector<std::uint8_t> truncated_variant_midcode = raw_bytes({
        0x02, 0x00, 0x00, 0x0A, 0x02, 0x04,
        0x04, 0x00, 0x32, 0x0A,
        0x01, 0x00,
        0x07, 0x00, 0x00});
    error = expect_error(truncated_variant_midcode);
    CHECK(error.code == ErrorCode::RecordLengthMismatch);
}

std::string hex_view(const fast::BytesView& view) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(view.size * 2);
    for (std::size_t i = 0; i < view.size; ++i) {
        result.push_back(digits[view.data[i] >> 4]);
        result.push_back(digits[view.data[i] & 0x0F]);
    }
    return result;
}

std::string format_fast_value(const fast::FieldView& field) {
    switch (field.type) {
        case DataType::ZeroBytes:
            return "B0";
        case DataType::U1:
        case DataType::U2:
        case DataType::U4:
        case DataType::U8:
        case DataType::Nibble:
            return std::to_string(field.uinteger);
        case DataType::I1:
        case DataType::I2:
        case DataType::I4:
        case DataType::I8:
            return std::to_string(field.sinteger);
        case DataType::R4:
        case DataType::R8:
            return format_double(field.real);
        case DataType::FixedChar:
        case DataType::VariableChar:
        case DataType::LongVariableChar:
            return quote_string(std::string(field.text));
        case DataType::Binary:
        case DataType::VariableBytes:
            return hex_view(field.bytes);
        case DataType::BitFieldD:
            return "count=" + std::to_string(field.bits.bit_count) +
                   ";packed=" + hex_view(field.bits.packed);
        case DataType::NibbleArray: {
            std::string result = "[";
            for (std::uint16_t i = 0; i < field.nibbles.count; ++i) {
                if (i) result += ',';
                result += std::to_string(field.nibbles.nibble_at(i));
            }
            return result += ']';
        }
        case DataType::U1Array:
        case DataType::U2Array:
        case DataType::U4Array:
        case DataType::U8Array: {
            std::string result = "[";
            for (std::uint16_t i = 0; i < field.array.count; ++i) {
                if (i) result += ',';
                result += std::to_string(field.array.uint_at(i));
            }
            return result += ']';
        }
        case DataType::I1Array:
        case DataType::I2Array:
        case DataType::I4Array:
        case DataType::I8Array: {
            std::string result = "[";
            for (std::uint16_t i = 0; i < field.array.count; ++i) {
                if (i) result += ',';
                result += std::to_string(field.array.int_at(i));
            }
            return result += ']';
        }
        case DataType::R4Array:
        case DataType::R8Array: {
            std::string result = "[";
            for (std::uint16_t i = 0; i < field.array.count; ++i) {
                if (i) result += ',';
                result += format_double(field.array.real_at(i));
            }
            return result += ']';
        }
        default:
            return data_type_name(field.type);
    }
}

std::string format_fast_field(const fast::FieldView& field) {
    std::ostringstream stream;
    stream << field.field_index << ':' << std::string(field.name) << '@' << field.offset
           << '+' << field.encoded_size << ' ' << data_type_name(field.type);
    if (field.name == "GEN_DATA") {
        stream << "[code=" << static_cast<int>(field.variant_code) << ']';
    }
    stream << '=' << format_fast_value(field);
    return stream.str();
}

std::string format_fast_record(const fast::RecordView& record,
                              const std::vector<std::string>& fields) {
    std::ostringstream stream;
    stream << std::string(record.name) << " key=" << static_cast<int>(record.header.type) << ','
           << static_cast<int>(record.header.subtype) << " offset=" << record.header.offset
           << " body=" << record.header.body_offset << " end=" << record.header.end_offset
           << " len=" << record.header.length;
    if (record.has_head_num) stream << " head=" << static_cast<int>(record.head_num);
    if (record.has_site_num) stream << " site=" << static_cast<int>(record.site_num);
    if (record.has_site_group) stream << " group=" << static_cast<int>(record.site_group);
    for (const std::string& field : fields) {
        stream << " | " << field;
    }
    return stream.str();
}

struct FastTraceCollector : fast::Handler {
    std::vector<std::string> trace;
    std::vector<std::string> current_fields;

    void on_field(const fast::FieldView& field) override {
        current_fields.push_back(format_fast_field(field));
    }

    void on_record(const fast::RecordView& record) override {
        trace.push_back(format_fast_record(record, current_fields));
        current_fields.clear();
    }
};

FastTraceCollector run_fast_once(const std::vector<std::uint8_t>& stream) {
    FastTraceCollector collector;
    fast::Parser parser(collector);
    CHECK(parser.feed(stream.data(), stream.size()) == FeedStatus::Ok);
    CHECK(parser.finish() == FeedStatus::Ok);
    CHECK(!parser.has_error());
    return collector;
}

FastTraceCollector run_fast_chunks(const std::vector<std::uint8_t>& stream, std::size_t chunk_size) {
    FastTraceCollector collector;
    fast::Parser parser(collector);
    for (std::size_t begin = 0; begin < stream.size(); begin += chunk_size) {
        const std::size_t count = std::min(chunk_size, stream.size() - begin);
        CHECK(parser.feed(stream.data() + begin, count) == FeedStatus::Ok);
    }
    CHECK(parser.finish() == FeedStatus::Ok);
    CHECK(!parser.has_error());
    return collector;
}

ParseError run_fast_error(const std::vector<std::uint8_t>& stream, std::size_t chunk_size) {
    FastTraceCollector collector;
    fast::Parser parser(collector);
    if (chunk_size == 0) {
        parser.feed(stream.data(), stream.size());
    } else {
        for (std::size_t begin = 0; begin < stream.size(); begin += chunk_size) {
            const std::size_t count = std::min(chunk_size, stream.size() - begin);
            parser.feed(stream.data() + begin, count);
        }
    }
    parser.finish();
    CHECK(parser.has_error());
    return parser.error();
}

void test_fast_parser() {
    for (Endian endian : {Endian::Little, Endian::Big}) {
        const std::vector<std::uint8_t> stream = build_canonical_stream(endian);
        const FastTraceCollector baseline = run_fast_once(stream);
        CHECK(baseline.trace.size() == 15);

        std::string joined;
        for (const std::string& line : baseline.trace) {
            joined += line;
            joined.push_back('\n');
        }
        CHECK(joined.find("RTN_STAT@") != std::string::npos);
        CHECK(joined.find("N*n[]=[1,2,3,15]") != std::string::npos);
        CHECK(joined.find("DIE-A-0001") != std::string::npos);
        CHECK(joined.find("code=99") == std::string::npos);
        CHECK(joined.find("code=13") != std::string::npos);
        CHECK(joined.find("GEN_DATA@12+1 B0[code=0]") != std::string::npos);
        CHECK(joined.find("GEN_DATA@62+2 N*1[code=13]") != std::string::npos);

        for (std::size_t chunk = 1; chunk <= stream.size(); ++chunk) {
            const FastTraceCollector chunked = run_fast_chunks(stream, chunk);
            if (chunked.trace != baseline.trace) {
                std::fprintf(stderr, "fast trace mismatch endian=%d chunk=%zu\n",
                             static_cast<int>(endian), chunk);
                for (std::size_t i = 0; i < baseline.trace.size(); ++i) {
                    if (baseline.trace[i] != chunked.trace[i]) {
                        std::fprintf(stderr, "--- expected ---\n%s\n--- actual ---\n%s\n",
                                     baseline.trace[i].c_str(), chunked.trace[i].c_str());
                        break;
                    }
                }
                std::abort();
            }
        }
        for (std::uint64_t seed = 1; seed <= 32; ++seed) {
            FastTraceCollector collector;
            fast::Parser parser(collector);
            Lcg rng{seed * 11400714819323198485ULL};
            std::size_t begin = 0;
            while (begin < stream.size()) {
                const std::size_t chunk_size = 1 + rng.next(192);
                const std::size_t count = std::min(chunk_size, stream.size() - begin);
                CHECK(parser.feed(stream.data() + begin, count) == FeedStatus::Ok);
                begin += count;
            }
            CHECK(parser.finish() == FeedStatus::Ok);
            CHECK(collector.trace == baseline.trace);
        }
    }

    const std::vector<std::uint8_t> bad_variant = raw_bytes({
        0x02, 0x00, 0x00, 0x0A, 0x02, 0x04,
        0x03, 0x00, 0x32, 0x0A,
        0x01, 0x00,
        0x55});
    ParseError error = run_fast_error(bad_variant, 0);
    CHECK(error.code == ErrorCode::InvalidVariantType);
    CHECK(error.offset == 12);
    for (std::size_t chunk : {1u, 6u, 11u, 12u, 13u}) {
        const ParseError chunked = run_fast_error(bad_variant, chunk);
        CHECK(chunked.code == error.code);
        CHECK(chunked.offset == error.offset);
    }

    const std::vector<std::uint8_t> bad_cpu =
        raw_bytes({0x02, 0x00, 0x00, 0x0A, 0x7F, 0x04});
    error = run_fast_error(bad_cpu, 0);
    CHECK(error.code == ErrorCode::UnknownByteOrder);
    CHECK(error.offset == 4);
    error = run_fast_error({}, 0);
    CHECK(error.code == ErrorCode::TruncatedStream);
    CHECK(error.offset == 0);
}

}  // namespace

int main() {
    test_canonical_stream(Endian::Little);
    test_canonical_stream(Endian::Big);
    test_error_cases();
    test_fast_parser();
    std::printf("stdf4 tests passed\n");
    return 0;
}
