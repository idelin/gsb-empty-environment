#include "grib2/stream_parser.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace grib2;

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__ << " " #condition "\n"; \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (false)

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        const auto actual_value = (actual);                                                      \
        const auto expected_value = (expected);                                                  \
        if (!(actual_value == expected_value)) {                                                  \
            std::cerr << "CHECK_EQ failed: " << __FILE__ << ':' << __LINE__ << " " #actual       \
                      << " != " #expected << '\n';                                                \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (false)

std::uint32_t float_bits(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

std::string hex_bytes(const std::vector<std::uint8_t>& bytes) {
    std::ostringstream out;
    out << std::hex;
    for (std::uint8_t byte : bytes) {
        out << static_cast<unsigned>(byte) << ',';
    }
    return out.str();
}

struct ByteWriter {
    std::vector<std::uint8_t> data;

    void u8(std::uint8_t value) { data.push_back(value); }
    void u16(std::uint16_t value) {
        data.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
        data.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    }
    void u32(std::uint32_t value) {
        data.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
        data.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
        data.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
        data.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    }
    void u64(std::uint64_t value) {
        for (int shift = 56; shift >= 0; shift -= 8) {
            data.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
        }
    }
    void i16(std::int16_t value) { u16(static_cast<std::uint16_t>(value)); }
    void i32(std::int32_t value) { u32(static_cast<std::uint32_t>(value)); }
    void f32(float value) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        u32(bits);
    }
    void bytes(const std::vector<std::uint8_t>& value) {
        data.insert(data.end(), value.begin(), value.end());
    }
    void patch_u32(std::size_t offset, std::uint32_t value) {
        data[offset] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
        data[offset + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
        data[offset + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
        data[offset + 3] = static_cast<std::uint8_t>(value & 0xFFU);
    }
    void patch_u64(std::size_t offset, std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            data[offset + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xFFU);
        }
    }
};

std::size_t begin_section(ByteWriter& writer, std::uint8_t number) {
    const std::size_t position = writer.data.size();
    writer.u32(0);
    writer.u8(number);
    return position;
}

void end_section(ByteWriter& writer, std::size_t position) {
    writer.patch_u32(position, static_cast<std::uint32_t>(writer.data.size() - position));
}

std::size_t write_section1(ByteWriter& writer) {
    const std::size_t position = begin_section(writer, 1);
    writer.u16(7);
    writer.u16(0);
    writer.u8(2);
    writer.u8(0);
    writer.u8(1);
    writer.u16(2026);
    writer.u8(12);
    writer.u8(10);
    writer.u8(2);
    writer.u8(0);
    writer.u8(0);
    writer.u8(1);
    writer.u8(0);
    end_section(writer, position);
    CHECK_EQ(writer.data.size() - position, 21U);
    return position;
}

void write_section2(ByteWriter& writer) {
    const std::size_t position = begin_section(writer, 2);
    const char local_payload[] = {'L', 'O', 'C', 'A', 'L'};
    for (char byte : local_payload) {
        writer.u8(static_cast<std::uint8_t>(byte));
    }
    end_section(writer, position);
    CHECK_EQ(writer.data.size() - position, 10U);
}

std::size_t write_grid3(ByteWriter& writer, std::uint32_t ni, std::uint32_t nj) {
    const std::size_t position = begin_section(writer, 3);
    writer.u8(0);
    writer.u32(ni * nj);
    writer.u8(0);
    writer.u8(0);
    writer.u16(0);
    writer.u8(0);
    writer.u8(0);
    writer.u32(0);
    writer.u8(0);
    writer.u32(0);
    writer.u8(0);
    writer.u32(0);
    writer.u32(ni);
    writer.u32(nj);
    writer.u32(0);
    writer.u32(0);
    writer.i32(0);
    writer.i32(0);
    writer.u8(0x40);
    writer.i32(180000000);
    writer.i32(360000000);
    writer.i32(1000000);
    writer.i32(1000000);
    writer.u8(0x40);
    end_section(writer, position);
    CHECK_EQ(writer.data.size() - position, 72U);
    return position;
}

std::size_t write_product4(ByteWriter& writer, std::uint8_t category,
                           std::uint8_t parameter, std::uint32_t forecast_time) {
    const std::size_t position = begin_section(writer, 4);
    writer.u16(0);
    writer.u16(0);
    writer.u8(category);
    writer.u8(parameter);
    writer.u8(0);
    writer.u8(0);
    writer.u8(0);
    writer.u16(0);
    writer.u8(0);
    writer.u8(1);
    writer.u32(forecast_time);
    writer.u8(1);
    writer.u8(0);
    writer.i32(0);
    writer.u8(255);
    writer.u8(0);
    writer.i32(0);
    end_section(writer, position);
    CHECK_EQ(writer.data.size() - position, 34U);
    return position;
}

enum class BitmapMode { Absent, Embedded, Previous };

struct Dataset {
    std::uint32_t ni = 4;
    std::uint32_t nj = 4;
    bool emit_local = false;
    bool emit_grid = true;
    BitmapMode bitmap_mode = BitmapMode::Absent;
    std::vector<std::uint8_t> bitmap_bits;
    std::uint8_t bits_per_value = 16;
    float reference_value = 0.0F;
    std::int16_t binary_scale = 0;
    std::int16_t decimal_scale = 0;
    std::uint8_t field_type = 0;
    std::vector<std::uint64_t> packed_values;
    std::uint8_t parameter_category = 0;
    std::uint8_t parameter_number = 0;
    std::uint32_t forecast_time = 0;
};

std::vector<std::uint8_t> pack_bit_values(const std::vector<std::uint64_t>& values,
                                          std::uint32_t width) {
    std::vector<std::uint8_t> output;
    if (width == 0) {
        return output;
    }
    std::uint64_t accumulator = 0;
    unsigned valid_bits = 0;
    const std::uint64_t mask = (width == 64U) ? ~std::uint64_t{0}
                                               : ((std::uint64_t{1} << width) - 1U);
    for (std::uint64_t value : values) {
        accumulator = (accumulator << width) | (value & mask);
        valid_bits += width;
        while (valid_bits >= 8U) {
            const unsigned shift = valid_bits - 8U;
            output.push_back(static_cast<std::uint8_t>((accumulator >> shift) & 0xFFU));
            valid_bits -= 8U;
            accumulator = (valid_bits == 0)
                              ? 0
                              : (accumulator & ((std::uint64_t{1} << valid_bits) - 1U));
        }
    }
    if (valid_bits != 0) {
        output.push_back(static_cast<std::uint8_t>((accumulator << (8U - valid_bits)) & 0xFFU));
    }
    return output;
}

std::vector<std::uint8_t> make_bitmap(std::uint32_t point_count, std::uint64_t seed,
                                      std::uint32_t& valid_count) {
    std::vector<std::uint8_t> bitmap((point_count + 7U) / 8U, 0);
    std::mt19937_64 rng(seed);
    valid_count = 0;
    for (std::uint32_t point = 0; point < point_count; ++point) {
        if ((rng() & 1U) != 0 || point == 0 || point + 1 == point_count) {
            bitmap[point >> 3] |= static_cast<std::uint8_t>(0x80U >> (point & 7U));
            ++valid_count;
        }
    }
    return bitmap;
}

struct Layout {
    std::size_t total_length_field = 8;
    std::size_t section1 = 0;
    std::vector<std::size_t> grids;
    std::vector<std::size_t> products;
    std::vector<std::size_t> representations;
    std::vector<std::size_t> bitmaps;
    std::vector<std::size_t> data_sections;
    std::size_t terminator = 0;
};

struct BuiltMessage {
    std::vector<std::uint8_t> bytes;
    Layout layout;
};

BuiltMessage build_message(const std::vector<Dataset>& datasets) {
    ByteWriter writer;
    Layout layout;

    writer.bytes({'G', 'R', 'I', 'B'});
    writer.u16(0);
    writer.u8(0);
    writer.u8(2);
    layout.total_length_field = writer.data.size();
    writer.u64(0);

    layout.section1 = write_section1(writer);

    for (const Dataset& dataset : datasets) {
        if (dataset.emit_local) {
            write_section2(writer);
        }
        if (dataset.emit_grid) {
            layout.grids.push_back(write_grid3(writer, dataset.ni, dataset.nj));
        }
        layout.products.push_back(
            write_product4(writer, dataset.parameter_category, dataset.parameter_number,
                            dataset.forecast_time));

        const std::size_t representation_position = begin_section(writer, 5);
        writer.u32(static_cast<std::uint32_t>(dataset.packed_values.size()));
        writer.u16(0);
        writer.f32(dataset.reference_value);
        writer.i16(dataset.binary_scale);
        writer.i16(dataset.decimal_scale);
        writer.u8(dataset.bits_per_value);
        writer.u8(dataset.field_type);
        end_section(writer, representation_position);
        layout.representations.push_back(representation_position);

        const std::size_t bitmap_position = begin_section(writer, 6);
        if (dataset.bitmap_mode == BitmapMode::Embedded) {
            writer.u8(0);
            writer.bytes(dataset.bitmap_bits);
        } else if (dataset.bitmap_mode == BitmapMode::Previous) {
            writer.u8(254);
        } else {
            writer.u8(255);
        }
        end_section(writer, bitmap_position);
        layout.bitmaps.push_back(bitmap_position);

        const std::vector<std::uint8_t> packed =
            pack_bit_values(dataset.packed_values, dataset.bits_per_value);
        const std::size_t data_position = begin_section(writer, 7);
        writer.bytes(packed);
        end_section(writer, data_position);
        layout.data_sections.push_back(data_position);
    }

    layout.terminator = writer.data.size();
    writer.u8(0x37);
    writer.u8(0x37);
    writer.u8(0x37);
    writer.u8(0x37);
    writer.patch_u64(layout.total_length_field, writer.data.size());

    return {std::move(writer.data), layout};
}

struct ValueRecord {
    std::uint32_t index;
    std::uint32_t float_bits;

    bool operator==(const ValueRecord&) const = default;
};

struct Trace {
    std::vector<std::string> events;
    std::vector<std::vector<ValueRecord>> batches;
    std::uint64_t begins = 0;
    std::uint64_t ends = 0;

    bool operator==(const Trace& other) const {
        return events == other.events && batches == other.batches && begins == other.begins &&
               ends == other.ends;
    }
};

struct RecordingObserver : EventObserver {
    Trace trace;

    void add(const std::string& event) { trace.events.push_back(event); }

    void on_message_begin(const MessageBeginInfo& info) override {
        ++trace.begins;
        std::ostringstream out;
        out << "BEGIN index=" << info.message_index << " offset=" << info.stream_offset
            << " length=" << info.declared_length << " discipline="
            << static_cast<unsigned>(info.discipline) << " edition="
            << static_cast<unsigned>(info.edition);
        add(out.str());
    }

    void on_message_end(const MessageEndInfo& info) override {
        ++trace.ends;
        std::ostringstream out;
        out << "END index=" << info.message_index << " start=" << info.start_offset
            << " end=" << info.end_offset << " length=" << info.declared_length;
        add(out.str());
    }

    void on_section_header(const SectionInfo& section) override {
        std::ostringstream out;
        out << "SECTION number=" << static_cast<unsigned>(section.number) << " group="
            << section.group_index << " offset=" << section.offset
            << " length=" << section.length << " payload_offset=" << section.payload_offset
            << " payload_length=" << section.payload_length;
        add(out.str());
    }

    void on_identification(const IdentificationInfo& info,
                           const SectionInfo& section) override {
        std::ostringstream out;
        out << "IDENT offset=" << section.offset << " center=" << info.center
            << " subcenter=" << info.subcenter << " master="
            << static_cast<unsigned>(info.master_table_version) << " year=" << info.year
            << " month=" << static_cast<unsigned>(info.month)
            << " day=" << static_cast<unsigned>(info.day)
            << " hour=" << static_cast<unsigned>(info.hour)
            << " minute=" << static_cast<unsigned>(info.minute)
            << " second=" << static_cast<unsigned>(info.second)
            << " status=" << static_cast<unsigned>(info.production_status)
            << " type=" << static_cast<unsigned>(info.data_type);
        add(out.str());
    }

    void on_grid_definition(const GridDefinitionInfo& grid,
                            const SectionInfo& section) override {
        std::ostringstream out;
        out << "GRID offset=" << section.offset << " template=" << grid.template_number
            << " points=" << grid.number_of_points << " ni=" << grid.ni << " nj=" << grid.nj
            << " la1=" << grid.latitude_first << " lo1=" << grid.longitude_first
            << " la2=" << grid.latitude_last << " lo2=" << grid.longitude_last
            << " di=" << grid.grid_increment_i << " dj=" << grid.grid_increment_j
            << " scan=" << static_cast<unsigned>(grid.scanning_mode)
            << " template_bytes=" << hex_bytes(grid.template_bytes);
        add(out.str());
    }

    void on_grid_reused(const GridDefinitionInfo& grid,
                        const SectionInfo& section) override {
        std::ostringstream out;
        out << "GRID_REUSED offset=" << section.offset << " group=" << section.group_index
            << " template=" << grid.template_number << " points=" << grid.number_of_points
            << " ni=" << grid.ni << " nj=" << grid.nj;
        add(out.str());
    }

    void on_product_definition(const ProductDefinitionInfo& product,
                               const SectionInfo& section) override {
        std::ostringstream out;
        out << "PRODUCT offset=" << section.offset << " template=" << product.template_number
            << " category=" << static_cast<unsigned>(product.parameter_category)
            << " parameter=" << static_cast<unsigned>(product.parameter_number)
            << " forecast_time=" << product.forecast_time
            << " surface1=" << static_cast<unsigned>(product.first_surface_type)
            << " value1=" << product.first_surface_value
            << " surface2=" << static_cast<unsigned>(product.second_surface_type)
            << " value2=" << product.second_surface_value
            << " template_bytes=" << hex_bytes(product.template_bytes);
        add(out.str());
    }

    void on_data_representation(const DataRepresentationInfo& representation,
                                const SectionInfo& section) override {
        std::ostringstream out;
        out << "REPR offset=" << section.offset << " template="
            << representation.template_number << " values="
            << representation.number_of_values << " ref_bits="
            << float_bits(representation.reference_value) << " e="
            << representation.binary_scale_factor << " d="
            << representation.decimal_scale_factor << " width="
            << static_cast<unsigned>(representation.bits_per_value)
            << " field_type=" << static_cast<unsigned>(representation.original_field_type)
            << " template_bytes=" << hex_bytes(representation.template_bytes);
        add(out.str());
    }

    void on_bitmap(const BitmapInfo& bitmap, const SectionInfo& section) override {
        std::ostringstream out;
        out << "BITMAP offset=" << section.offset << " indicator="
            << static_cast<unsigned>(bitmap.indicator) << " kind="
            << static_cast<unsigned>(bitmap.kind) << " points=" << bitmap.grid_point_count
            << " bytes=" << bitmap.bitmap_byte_length << " valid="
            << bitmap.valid_point_count << " active=" << bitmap.bitmap_active;
        add(out.str());
    }

    void on_grid_values(const GridValueBatch& batch) override {
        std::vector<ValueRecord> copied;
        std::ostringstream header;
        header << "BATCH size=" << batch.values.size();
        add(header.str());
        for (std::size_t i = 0; i < batch.values.size(); ++i) {
            const ValueRecord record{batch.grid_index(i), float_bits(batch.values[i])};
            copied.push_back(record);
            std::ostringstream value;
            value << "VALUE index=" << record.index << " bits=" << record.float_bits;
            add(value.str());
        }
        trace.batches.push_back(std::move(copied));
    }
};

struct ValueCollector : EventObserver {
    std::vector<std::uint32_t> indices;
    std::vector<float> values;

    void on_grid_values(const GridValueBatch& batch) override {
        indices.reserve(indices.size() + batch.values.size());
        for (std::size_t i = 0; i < batch.values.size(); ++i) {
            indices.push_back(batch.grid_index(i));
        }
        values.insert(values.end(), batch.values.begin(), batch.values.end());
    }
};

GribError parse_bytes(const std::vector<std::uint8_t>& bytes, EventObserver& observer,
                      std::size_t chunk_size) {
    Grib2StreamParser parser(&observer);
    if (chunk_size == 0) {
        GribError error = parser.feed(bytes.data(), bytes.size());
        if (error) {
            return error;
        }
        return parser.finish();
    }

    for (std::size_t offset = 0; offset < bytes.size(); offset += chunk_size) {
        const std::size_t size = std::min(chunk_size, bytes.size() - offset);
        GribError error = parser.feed(bytes.data() + offset, size);
        if (error) {
            return error;
        }
    }
    return parser.finish();
}

std::optional<Trace> run_trace(const std::vector<std::uint8_t>& bytes,
                              std::size_t chunk_size) {
    RecordingObserver observer;
    GribError error = parse_bytes(bytes, observer, chunk_size);
    if (error) {
        std::cerr << "unexpected parse error: " << error_code_name(error.code) << " at "
                  << error.offset << ": " << error.message << '\n';
        return std::nullopt;
    }
    return std::move(observer.trace);
}

std::optional<Trace> run_random_chunks(const std::vector<std::uint8_t>& bytes,
                                      std::uint64_t seed) {
    RecordingObserver observer;
    Grib2StreamParser parser(&observer);
    std::mt19937_64 rng(seed);
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        std::size_t chunk = static_cast<std::size_t>((rng() % 128U) + 1U);
        chunk = std::min(chunk, bytes.size() - offset);
        GribError error = parser.feed(bytes.data() + offset, chunk);
        if (error) {
            std::cerr << "unexpected random-chunk error: " << error_code_name(error.code)
                      << " at " << error.offset << ": " << error.message << '\n';
            return std::nullopt;
        }
        offset += chunk;
    }
    GribError error = parser.finish();
    if (error) {
        std::cerr << "unexpected random finish error: " << error_code_name(error.code)
                  << " at " << error.offset << ": " << error.message << '\n';
        return std::nullopt;
    }
    return std::move(observer.trace);
}

Dataset make_width_dataset(std::uint8_t width, std::uint64_t seed) {
    Dataset dataset;
    dataset.ni = 37;
    dataset.nj = 1;
    dataset.bits_per_value = width;
    dataset.reference_value = 0.25F;
    dataset.binary_scale = 0;
    dataset.decimal_scale = 0;
    const std::uint32_t count = dataset.ni * dataset.nj;
    std::mt19937_64 rng(seed);
    const std::uint64_t mask = (width == 64U) ? ~std::uint64_t{0}
                                               : ((std::uint64_t{1} << width) - 1U);
    dataset.packed_values.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        dataset.packed_values.push_back(rng() & mask);
    }
    return dataset;
}

std::vector<std::uint8_t> build_equivalence_stream() {
    std::vector<std::uint8_t> stream;

    for (unsigned width_value : {1U, 2U, 3U, 7U, 8U, 12U, 13U, 16U, 24U, 31U}) {
        const std::uint8_t width = static_cast<std::uint8_t>(width_value);
        BuiltMessage message = build_message({make_width_dataset(width, 0x1000U + width_value)});
        stream.insert(stream.end(), message.bytes.begin(), message.bytes.end());
    }

    Dataset bitmap_dataset;
    bitmap_dataset.ni = 64;
    bitmap_dataset.nj = 1;
    bitmap_dataset.bitmap_mode = BitmapMode::Embedded;
    bitmap_dataset.bits_per_value = 7;
    bitmap_dataset.reference_value = -2.0F;
    bitmap_dataset.binary_scale = -1;
    bitmap_dataset.decimal_scale = 2;
    std::uint32_t valid = 0;
    bitmap_dataset.bitmap_bits = make_bitmap(64, 0xBEEF, valid);
    std::mt19937_64 rng(0xCAFE);
    for (std::uint32_t i = 0; i < valid; ++i) {
        bitmap_dataset.packed_values.push_back(rng() & 0x7FU);
    }
    BuiltMessage bitmap_message = build_message({bitmap_dataset});
    stream.insert(stream.end(), bitmap_message.bytes.begin(), bitmap_message.bytes.end());

    Dataset repeated_grid;
    repeated_grid.ni = 5;
    repeated_grid.nj = 5;
    repeated_grid.emit_local = true;
    repeated_grid.bitmap_mode = BitmapMode::Embedded;
    repeated_grid.bits_per_value = 3;
    repeated_grid.reference_value = 10.0F;
    repeated_grid.binary_scale = 1;
    repeated_grid.decimal_scale = 0;
    std::uint32_t repeated_valid = 0;
    repeated_grid.bitmap_bits = make_bitmap(25, 0x1234, repeated_valid);
    for (std::uint32_t i = 0; i < repeated_valid; ++i) {
        repeated_grid.packed_values.push_back(static_cast<std::uint64_t>(i & 0x7U));
    }

    Dataset reused_bitmap;
    reused_bitmap.ni = 5;
    reused_bitmap.nj = 5;
    reused_bitmap.emit_grid = false;
    reused_bitmap.bitmap_mode = BitmapMode::Previous;
    reused_bitmap.bits_per_value = 12;
    reused_bitmap.reference_value = -1.5F;
    reused_bitmap.binary_scale = 2;
    reused_bitmap.decimal_scale = 1;
    for (std::uint32_t i = 0; i < repeated_valid; ++i) {
        reused_bitmap.packed_values.push_back((i * 97U + 13U) & 0xFFFU);
    }
    reused_bitmap.parameter_number = 123;
    reused_bitmap.forecast_time = 6;

    Dataset full_repeat;
    full_repeat.ni = 3;
    full_repeat.nj = 3;
    full_repeat.emit_local = true;
    full_repeat.bitmap_mode = BitmapMode::Absent;
    full_repeat.bits_per_value = 5;
    full_repeat.reference_value = 0.0F;
    full_repeat.binary_scale = 0;
    full_repeat.decimal_scale = 0;
    for (std::uint64_t value = 0; value < 9; ++value) {
        full_repeat.packed_values.push_back(value);
    }

    BuiltMessage repeated_message =
        build_message({repeated_grid, reused_bitmap, full_repeat});
    stream.insert(stream.end(), repeated_message.bytes.begin(), repeated_message.bytes.end());

    return stream;
}

void test_equivalence_across_chunks() {
    const std::vector<std::uint8_t> stream = build_equivalence_stream();
    const std::optional<Trace> whole = run_trace(stream, 0);
    CHECK(whole.has_value());
    if (!whole) {
        return;
    }
    CHECK_EQ(whole->begins, 12ULL);
    CHECK_EQ(whole->ends, 12ULL);

    bool saw_reused_grid = false;
    bool saw_reused_bitmap = false;
    bool saw_embedded_bitmap = false;
    for (const std::string& event : whole->events) {
        if (event.rfind("GRID_REUSED", 0) == 0) {
            saw_reused_grid = true;
        }
        if (event.find("indicator=254") != std::string::npos) {
            saw_reused_bitmap = true;
        }
        if (event.find("indicator=0 ") != std::string::npos) {
            saw_embedded_bitmap = true;
        }
    }
    CHECK(saw_reused_grid);
    CHECK(saw_reused_bitmap);
    CHECK(saw_embedded_bitmap);

    const std::size_t chunk_sizes[] = {1, 2, 3, 4, 5, 7, 8, 13, 16, 31, 37, 64, 127, 256,
                                       4096, 65536};
    for (std::size_t chunk_size : chunk_sizes) {
        const std::optional<Trace> chunked = run_trace(stream, chunk_size);
        CHECK(chunked.has_value());
        if (chunked) {
            CHECK(*chunked == *whole);
        }
    }

    for (std::uint64_t seed = 1; seed <= 32; ++seed) {
        const std::optional<Trace> random_trace = run_random_chunks(stream, seed);
        CHECK(random_trace.has_value());
        if (random_trace) {
            CHECK(*random_trace == *whole);
        }
    }
}

void test_exact_simple_values_and_bitmap_mapping() {
    Dataset simple;
    simple.ni = 2;
    simple.nj = 2;
    simple.bits_per_value = 4;
    simple.reference_value = 1.0F;
    simple.packed_values = {0, 1, 2, 15};
    BuiltMessage simple_message = build_message({simple});

    ValueCollector whole_collector;
    GribError error = parse_bytes(simple_message.bytes, whole_collector, 0);
    CHECK(!error);
    CHECK_EQ(whole_collector.indices.size(), 4U);
    CHECK_EQ(whole_collector.values.size(), 4U);
    const std::uint32_t expected_bits[] = {float_bits(1.0F), float_bits(2.0F),
                                           float_bits(3.0F), float_bits(16.0F)};
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK_EQ(whole_collector.indices[i], static_cast<std::uint32_t>(i));
        CHECK_EQ(float_bits(whole_collector.values[i]), expected_bits[i]);
    }

    ValueCollector byte_collector;
    error = parse_bytes(simple_message.bytes, byte_collector, 1);
    CHECK(!error);
    CHECK_EQ(byte_collector.indices, whole_collector.indices);
    for (std::size_t i = 0; i < whole_collector.values.size(); ++i) {
        CHECK_EQ(float_bits(byte_collector.values[i]),
                 float_bits(whole_collector.values[i]));
    }

    Dataset bitmap;
    bitmap.ni = 8;
    bitmap.nj = 1;
    bitmap.bitmap_mode = BitmapMode::Embedded;
    bitmap.bitmap_bits = {0xB4U};
    bitmap.bits_per_value = 3;
    bitmap.reference_value = 0.0F;
    bitmap.packed_values = {7, 0, 3, 1};
    BuiltMessage bitmap_message = build_message({bitmap});

    ValueCollector bitmap_collector;
    error = parse_bytes(bitmap_message.bytes, bitmap_collector, 0);
    CHECK(!error);
    const std::vector<std::uint32_t> expected_indices = {0, 2, 3, 5};
    const std::vector<float> expected_values = {7.0F, 0.0F, 3.0F, 1.0F};
    CHECK_EQ(bitmap_collector.indices, expected_indices);
    CHECK_EQ(bitmap_collector.values.size(), expected_values.size());
    for (std::size_t i = 0; i < expected_values.size(); ++i) {
        CHECK_EQ(float_bits(bitmap_collector.values[i]), float_bits(expected_values[i]));
    }

    ValueCollector bitmap_byte_collector;
    error = parse_bytes(bitmap_message.bytes, bitmap_byte_collector, 1);
    CHECK(!error);
    CHECK_EQ(bitmap_byte_collector.indices, expected_indices);
    for (std::size_t i = 0; i < expected_values.size(); ++i) {
        CHECK_EQ(float_bits(bitmap_byte_collector.values[i]),
                 float_bits(expected_values[i]));
    }

    Dataset zero_bitmap;
    zero_bitmap.ni = 4;
    zero_bitmap.nj = 1;
    zero_bitmap.bitmap_mode = BitmapMode::Embedded;
    zero_bitmap.bitmap_bits = {0x00U};
    zero_bitmap.bits_per_value = 2;
    BuiltMessage zero_message = build_message({zero_bitmap});
    ValueCollector zero_collector;
    error = parse_bytes(zero_message.bytes, zero_collector, 0);
    CHECK(!error);
    CHECK_EQ(zero_collector.values.size(), 0U);

    Dataset zero_reuse;
    zero_reuse.ni = 4;
    zero_reuse.nj = 1;
    zero_reuse.emit_grid = false;
    zero_reuse.bitmap_mode = BitmapMode::Previous;
    zero_reuse.bits_per_value = 4;
    BuiltMessage zero_reuse_message = build_message({zero_bitmap, zero_reuse});
    ValueCollector zero_reuse_collector;
    error = parse_bytes(zero_reuse_message.bytes, zero_reuse_collector, 1);
    CHECK(!error);
    CHECK_EQ(zero_reuse_collector.values.size(), 0U);
}

GribError parse_error_once(const std::vector<std::uint8_t>& bytes, std::size_t chunk_size) {
    EventObserver observer;
    Grib2StreamParser parser(&observer);
    if (chunk_size == 0) {
        GribError error = parser.feed(bytes.data(), bytes.size());
        if (error) {
            return error;
        }
        return parser.finish();
    }
    for (std::size_t offset = 0; offset < bytes.size(); offset += chunk_size) {
        const std::size_t size = std::min(chunk_size, bytes.size() - offset);
        GribError error = parser.feed(bytes.data() + offset, size);
        if (error) {
            return error;
        }
    }
    return parser.finish();
}

void test_error_offsets_and_codes() {
    Dataset dataset;
    dataset.ni = 4;
    dataset.nj = 4;
    dataset.bits_per_value = 8;
    dataset.packed_values.resize(16);
    for (std::uint64_t& value : dataset.packed_values) {
        value = 0x5AU;
    }
    BuiltMessage valid = build_message({dataset});

    auto expect_error = [&](const std::vector<std::uint8_t>& mutated, ErrorCode code,
                            std::uint64_t offset) {
        GribError whole_error = parse_error_once(mutated, 0);
        CHECK(whole_error);
        CHECK_EQ(static_cast<std::uint32_t>(whole_error.code),
                 static_cast<std::uint32_t>(code));
        CHECK_EQ(whole_error.offset, offset);

        GribError byte_error = parse_error_once(mutated, 1);
        CHECK(byte_error);
        CHECK_EQ(static_cast<std::uint32_t>(byte_error.code),
                 static_cast<std::uint32_t>(code));
        CHECK_EQ(byte_error.offset, offset);
    };

    std::vector<std::uint8_t> bad_magic = valid.bytes;
    bad_magic[0] = 'X';
    expect_error(bad_magic, ErrorCode::InvalidMagic, 0);

    std::vector<std::uint8_t> bad_magic_third = valid.bytes;
    bad_magic_third[2] = 'X';
    expect_error(bad_magic_third, ErrorCode::InvalidMagic, 2);

    std::vector<std::uint8_t> bad_edition = valid.bytes;
    bad_edition[7] = 1;
    expect_error(bad_edition, ErrorCode::UnsupportedEdition, 7);

    std::vector<std::uint8_t> bad_terminator = valid.bytes;
    bad_terminator.back() ^= 0xFFU;
    expect_error(bad_terminator, ErrorCode::LengthTerminatorMismatch,
                 static_cast<std::uint64_t>(valid.bytes.size() - 1));

    std::vector<std::uint8_t> length_too_large = valid.bytes;
    const std::uint64_t new_length = static_cast<std::uint64_t>(valid.bytes.size()) + 1;
    for (int i = 0; i < 8; ++i) {
        length_too_large[valid.layout.total_length_field + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((new_length >> (56 - 8 * i)) & 0xFFU);
    }
    expect_error(length_too_large, ErrorCode::LengthTerminatorMismatch,
                 static_cast<std::uint64_t>(valid.layout.terminator));

    std::vector<std::uint8_t> bad_order = valid.bytes;
    bad_order[valid.layout.section1 + 4] = 2;
    expect_error(bad_order, ErrorCode::InvalidSectionOrder,
                 static_cast<std::uint64_t>(valid.layout.section1 + 4));

    std::vector<std::uint8_t> bad_section_order = valid.bytes;
    bad_section_order[valid.layout.products[0] + 4] = 5;
    expect_error(bad_section_order, ErrorCode::InvalidSectionOrder,
                 static_cast<std::uint64_t>(valid.layout.products[0] + 4));

    std::vector<std::uint8_t> missing_section7 = valid.bytes;
    missing_section7.resize(valid.layout.data_sections[0]);
    for (int i = 0; i < 4; ++i) {
        missing_section7.push_back(0x37U);
    }
    const std::uint64_t missing_section7_length = missing_section7.size();
    for (int i = 0; i < 8; ++i) {
        missing_section7[valid.layout.total_length_field + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((missing_section7_length >> (56 - 8 * i)) & 0xFFU);
    }
    expect_error(missing_section7, ErrorCode::InvalidSectionOrder,
                 static_cast<std::uint64_t>(valid.layout.data_sections[0]));

    std::vector<std::uint8_t> truncated_data = valid.bytes;
    truncated_data.resize(valid.layout.data_sections[0] + 4 + 3);
    GribError truncation_error = parse_error_once(truncated_data, 0);
    CHECK(truncation_error);
    CHECK_EQ(static_cast<std::uint32_t>(truncation_error.code),
             static_cast<std::uint32_t>(ErrorCode::TruncatedPayload));
    CHECK_EQ(truncation_error.offset, static_cast<std::uint64_t>(truncated_data.size()));

    GribError truncation_byte_error = parse_error_once(truncated_data, 1);
    CHECK(truncation_byte_error);
    CHECK_EQ(static_cast<std::uint32_t>(truncation_byte_error.code),
             static_cast<std::uint32_t>(ErrorCode::TruncatedPayload));
    CHECK_EQ(truncation_byte_error.offset,
             static_cast<std::uint64_t>(truncated_data.size()));

    ByteWriter missing_bitmap_writer;
    missing_bitmap_writer.bytes({'G', 'R', 'I', 'B'});
    missing_bitmap_writer.u16(0);
    missing_bitmap_writer.u8(0);
    missing_bitmap_writer.u8(2);
    const std::size_t length_field = missing_bitmap_writer.data.size();
    missing_bitmap_writer.u64(0);
    const std::size_t section1 = write_section1(missing_bitmap_writer);
    const std::size_t grid = write_grid3(missing_bitmap_writer, 4, 4);
    const std::size_t product = write_product4(missing_bitmap_writer, 0, 0, 0);
    const std::size_t representation = begin_section(missing_bitmap_writer, 5);
    missing_bitmap_writer.u32(16);
    missing_bitmap_writer.u16(0);
    missing_bitmap_writer.f32(0.0F);
    missing_bitmap_writer.i16(0);
    missing_bitmap_writer.i16(0);
    missing_bitmap_writer.u8(8);
    missing_bitmap_writer.u8(0);
    end_section(missing_bitmap_writer, representation);
    const std::size_t bitmap = begin_section(missing_bitmap_writer, 6);
    missing_bitmap_writer.u8(254);
    end_section(missing_bitmap_writer, bitmap);
    missing_bitmap_writer.u8(0x37);
    missing_bitmap_writer.u8(0x37);
    missing_bitmap_writer.u8(0x37);
    missing_bitmap_writer.u8(0x37);
    missing_bitmap_writer.patch_u64(length_field, missing_bitmap_writer.data.size());

    const std::vector<std::uint8_t> missing_bitmap = std::move(missing_bitmap_writer.data);
    GribError missing_error = parse_error_once(missing_bitmap, 0);
    CHECK(missing_error);
    CHECK_EQ(static_cast<std::uint32_t>(missing_error.code),
             static_cast<std::uint32_t>(ErrorCode::MissingPreviousBitmap));
    CHECK_EQ(missing_error.offset, static_cast<std::uint64_t>(bitmap + 5));
    GribError missing_byte_error = parse_error_once(missing_bitmap, 1);
    CHECK(missing_byte_error);
    CHECK_EQ(static_cast<std::uint32_t>(missing_byte_error.code),
             static_cast<std::uint32_t>(ErrorCode::MissingPreviousBitmap));
    CHECK_EQ(missing_byte_error.offset, static_cast<std::uint64_t>(bitmap + 5));

    (void)section1;
    (void)grid;
    (void)product;
}

void test_malformed_fuzz_does_not_crash() {
    const std::vector<std::uint8_t> base = build_equivalence_stream();
    std::mt19937_64 rng(0xF00DCAFEULL);
    for (int iteration = 0; iteration < 500; ++iteration) {
        std::vector<std::uint8_t> mutated = base;
        const std::size_t action = static_cast<std::size_t>(rng() % 4U);
        if (action == 0 && !mutated.empty()) {
            mutated.resize(static_cast<std::size_t>(rng() % (mutated.size() + 1U)));
        } else if (action == 1 && !mutated.empty()) {
            const std::size_t positions = 1U + static_cast<std::size_t>(rng() % 5U);
            for (std::size_t i = 0; i < positions && !mutated.empty(); ++i) {
                mutated[static_cast<std::size_t>(rng() % mutated.size())] =
                    static_cast<std::uint8_t>(rng() & 0xFFU);
            }
        } else if (action == 2 && !mutated.empty()) {
            const std::size_t position = static_cast<std::size_t>(rng() % mutated.size());
            mutated.insert(mutated.begin() + static_cast<std::ptrdiff_t>(position),
                           static_cast<std::uint8_t>(rng() & 0xFFU));
        } else if (!mutated.empty()) {
            const std::size_t position = static_cast<std::size_t>(rng() % mutated.size());
            mutated.erase(mutated.begin() + static_cast<std::ptrdiff_t>(position));
        }

        EventObserver observer;
        Grib2StreamParser parser(&observer);
        const std::size_t chunk = 1U + static_cast<std::size_t>(rng() % 64U);
        for (std::size_t offset = 0; offset < mutated.size(); offset += chunk) {
            const std::size_t size = std::min(chunk, mutated.size() - offset);
            GribError error = parser.feed(mutated.data() + offset, size);
            if (error) {
                break;
            }
        }
        if (!parser.failed()) {
            (void)parser.finish();
        }
    }
}

}  // namespace

int main() {
    test_equivalence_across_chunks();
    test_exact_simple_values_and_bitmap_mapping();
    test_error_offsets_and_codes();
    test_malformed_fuzz_does_not_crash();

    if (g_failures == 0) {
        std::cout << "grib2_stream tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " test check(s) failed\n";
    return 1;
}
