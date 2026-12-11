#include "bufr_stream/bufr.hpp"

#include "../src/parser_internal.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            std::cerr << "CHECK failed at line " << __LINE__ << ": " << #condition << '\n';      \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (0)

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        if (!((actual) == (expected))) {                                                          \
            std::cerr << "CHECK_EQ failed at line " << __LINE__ << ": " << #actual               \
                      << " != " << #expected << '\n';                                              \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (0)

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

void append_u24(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

std::uint16_t encode_wire(std::uint32_t code) {
    const std::uint32_t f = code / 100000U;
    const std::uint32_t x = (code / 1000U) % 100U;
    const std::uint32_t y = code % 1000U;
    return static_cast<std::uint16_t>((f << 14) | (x << 8) | y);
}

class BitWriter {
public:
    void write(std::uint64_t value, unsigned bits) {
        for (int bit = static_cast<int>(bits) - 1; bit >= 0; --bit) {
            const std::size_t byte_index = bit_count_ / 8;
            const unsigned shift = static_cast<unsigned>(7 - (bit_count_ % 8));
            if (byte_index >= bytes_.size()) bytes_.push_back(0);
            if (((value >> bit) & 1ULL) != 0) {
                bytes_[byte_index] |= static_cast<std::uint8_t>(1U << shift);
            }
            ++bit_count_;
        }
    }

    std::vector<std::uint8_t> finish() {
        while (bit_count_ % 8 != 0) write(0, 1);
        return bytes_;
    }

private:
    std::vector<std::uint8_t> bytes_;
    std::size_t bit_count_ = 0;
};

struct BuiltMessage {
    std::vector<std::uint8_t> bytes;
    std::size_t descriptor_offset = 0;
};

BuiltMessage make_message(const std::vector<std::uint32_t>& descriptors,
                         const std::vector<std::uint8_t>& data,
                         std::uint16_t subset_count, bool compressed) {
    std::vector<std::uint8_t> section1;
    append_u24(section1, 22);
    section1.push_back(0);
    append_u16(section1, 38);
    append_u16(section1, 0);
    section1.push_back(0);
    section1.push_back(0);
    section1.push_back(0);
    section1.push_back(0);
    section1.push_back(0);
    section1.push_back(40);
    section1.push_back(0);
    append_u16(section1, 2026);
    section1.push_back(12);
    section1.push_back(12);
    section1.push_back(0);
    section1.push_back(0);
    section1.push_back(0);
    CHECK_EQ(section1.size(), 22U);

    std::vector<std::uint8_t> section3;
    const std::uint32_t section3_length = 7U + static_cast<std::uint32_t>(descriptors.size()) * 2U;
    append_u24(section3, section3_length);
    section3.push_back(0);
    append_u16(section3, subset_count);
    section3.push_back(compressed ? 0xC0U : 0x80U);
    for (std::uint32_t code : descriptors) append_u16(section3, encode_wire(code));

    std::vector<std::uint8_t> section4;
    const std::uint32_t section4_length = 4U + static_cast<std::uint32_t>(data.size());
    append_u24(section4, section4_length);
    section4.push_back(0);
    section4.insert(section4.end(), data.begin(), data.end());

    std::vector<std::uint8_t> result;
    result.insert(result.end(), {'B', 'U', 'F', 'R'});
    const std::uint32_t total = static_cast<std::uint32_t>(
        8U + section1.size() + section3.size() + section4.size() + 4U);
    append_u24(result, total);
    result.push_back(4);
    result.insert(result.end(), section1.begin(), section1.end());
    const std::size_t descriptor_offset = result.size() + 7U;
    result.insert(result.end(), section3.begin(), section3.end());
    result.insert(result.end(), section4.begin(), section4.end());
    result.insert(result.end(), {'7', '7', '7', '7'});
    CHECK_EQ(result.size(), total);
    return BuiltMessage{std::move(result), descriptor_offset};
}

bufr::TableRegistry make_registry() {
    bufr::TableRegistry registry;
    registry.add_table_b({63001, "Custom eight bit", "Numeric", 0, 0, 8});
    registry.add_table_b({63002, "Custom referenced", "Numeric", 0, 100, 12});
    registry.add_table_d(363001, {63001, 63002});
    return registry;
}

std::span<const std::byte> as_bytes(const std::vector<std::uint8_t>& data) {
    return {reinterpret_cast<const std::byte*>(data.data()), data.size()};
}

std::pair<bufr::CollectingSink, bufr::StreamReport> decode_chunks(
    const std::vector<std::uint8_t>& data, bufr::TableRegistry& registry,
    std::size_t chunk_size) {
    bufr::CollectingSink sink;
    bufr::StreamDecoder decoder(registry, sink);
    for (std::size_t offset = 0; offset < data.size(); offset += chunk_size) {
        const std::size_t size = std::min(chunk_size, data.size() - offset);
        decoder.feed({reinterpret_cast<const std::byte*>(data.data() + offset), size});
    }
    bufr::StreamReport report = decoder.finish();
    return {std::move(sink), std::move(report)};
}

void check_chunk_equivalence(const std::vector<std::uint8_t>& data,
                             bufr::TableRegistry& registry,
                             const bufr::DecodeResult& whole) {
    const std::string expected = bufr::canonical_message(whole.messages.at(0));
    for (std::size_t chunk_size = 1; chunk_size <= 48; ++chunk_size) {
        auto [sink, report] = decode_chunks(data, registry, chunk_size);
        CHECK_EQ(report.status, bufr::StreamReport::Status::Ok);
        CHECK_EQ(sink.messages.size(), 1U);
        CHECK_EQ(sink.errors.size(), 0U);
        CHECK_EQ(bufr::canonical_message(sink.messages.at(0)), expected);
    }

    std::mt19937 rng(20261212U);
    for (int trial = 0; trial < 32; ++trial) {
        bufr::CollectingSink sink;
        bufr::StreamDecoder decoder(registry, sink);
        std::size_t offset = 0;
        while (offset < data.size()) {
            const std::size_t chunk = 1U + static_cast<std::size_t>(rng() % 23U);
            const std::size_t size = std::min(chunk, data.size() - offset);
            decoder.feed({reinterpret_cast<const std::byte*>(data.data() + offset), size});
            offset += size;
        }
        const bufr::StreamReport report = decoder.finish();
        CHECK_EQ(report.status, bufr::StreamReport::Status::Ok);
        CHECK_EQ(sink.messages.size(), 1U);
        CHECK_EQ(bufr::canonical_message(sink.messages.at(0)), expected);
    }
}

double field_value(const bufr::Message& message, std::uint32_t subset, std::size_t index) {
    return message.subsets.at(subset).fields.at(index).value;
}

void test_uncompressed_template_and_operators() {
    bufr::TableRegistry registry = make_registry();
    BitWriter bits;

    struct Row {
        std::uint64_t custom8;
        std::uint64_t custom_ref;
        std::uint64_t temperature15;
        std::uint64_t scaled_custom;
        std::uint64_t latitude;
        std::uint64_t month1;
        std::uint64_t day1;
        std::uint64_t month2;
        std::uint64_t day2;
    };
    const Row rows[2] = {
        {10, 50, 2731, 123, 12990, 12, 15, 12, 16},
        {20, 51, 2732, 124, 32767, 11, 1, 12, 31},
    };
    for (const Row& row : rows) {
        bits.write(row.custom8, 8);
        bits.write(row.custom_ref, 12);
        bits.write(row.temperature15, 15);
        bits.write(row.scaled_custom, 8);
        bits.write(row.latitude, 15);
        bits.write(row.month1, 4);
        bits.write(row.day1, 5);
        bits.write(row.month2, 4);
        bits.write(row.day2, 5);
    }
    const std::vector<std::uint8_t> data = bits.finish();
    const std::vector<std::uint32_t> descriptors = {
        363001, 201131, 12001, 201000, 202131, 63001, 202000,
        5002, 102002, 4002, 4003};
    BuiltMessage built = make_message(descriptors, data, 2, false);

    bufr::DecodeResult result = bufr::decode_all(as_bytes(built.bytes), registry);
    CHECK_EQ(result.report.status, bufr::StreamReport::Status::Ok);
    CHECK_EQ(result.errors.size(), 0U);
    CHECK_EQ(result.messages.size(), 1U);
    const bufr::Message& message = result.messages[0];
    CHECK_EQ(message.info.subset_count, 2U);
    CHECK_EQ(message.info.compressed, false);
    CHECK_EQ(message.info.root_descriptors.size(), descriptors.size());
    CHECK_EQ(message.subsets.size(), 2U);
    CHECK_EQ(message.subsets[0].fields.size(), 9U);
    CHECK_EQ(message.subsets[1].fields.size(), 9U);

    CHECK_EQ(message.subsets[0].fields[0].descriptor, 63001U);
    CHECK_EQ(message.subsets[0].fields[0].raw, 10U);
    CHECK_EQ(message.subsets[0].fields[1].descriptor, 63002U);
    CHECK_EQ(message.subsets[0].fields[1].reference, 100LL);
    CHECK(std::abs(field_value(message, 0, 1) - 150.0) < 1e-12);

    const bufr::Field& temperature = message.subsets[0].fields[2];
    CHECK_EQ(temperature.descriptor, 12001U);
    CHECK_EQ(temperature.width_bits, 15U);
    CHECK_EQ(temperature.scale, 1);
    CHECK_EQ(temperature.raw, 2731U);
    CHECK(std::abs(temperature.value - 273.1) < 1e-10);

    const bufr::Field& scaled = message.subsets[0].fields[3];
    CHECK_EQ(scaled.descriptor, 63001U);
    CHECK_EQ(scaled.width_bits, 8U);
    CHECK_EQ(scaled.scale, 3);
    CHECK(std::abs(scaled.value - 0.123) < 1e-12);

    const bufr::Field& latitude = message.subsets[0].fields[4];
    CHECK_EQ(latitude.descriptor, 5002U);
    CHECK_EQ(latitude.reference, -9000LL);
    CHECK(std::abs(latitude.value - 39.9) < 1e-10);

    CHECK_EQ(message.subsets[0].fields[5].descriptor, 4002U);
    CHECK_EQ(message.subsets[0].fields[5].raw, 12U);
    CHECK_EQ(message.subsets[0].fields[6].descriptor, 4003U);
    CHECK_EQ(message.subsets[0].fields[6].raw, 15U);
    CHECK_EQ(message.subsets[0].fields[7].raw, 12U);
    CHECK_EQ(message.subsets[0].fields[8].raw, 16U);

    CHECK_EQ(message.subsets[1].fields[4].missing, true);
    CHECK_EQ(message.subsets[1].fields[4].raw, 32767U);
    CHECK_EQ(message.subsets[1].fields[8].missing, true);
    CHECK_EQ(message.subsets[1].fields[8].raw, 31U);

    check_chunk_equivalence(built.bytes, registry, result);
}

void test_nested_delayed_replication() {
    bufr::TableRegistry registry = make_registry();
    BitWriter bits;

    struct SubsetData {
        std::uint64_t outer_factor;
        std::uint64_t inner_factors[2];
        std::vector<std::pair<std::uint64_t, std::uint64_t>> blocks;
        std::uint64_t hour;
    };
    const SubsetData subset0{2, {3, 2}, {{2730, 180}, {2731, 190}, {2732, 200},
                                         {2740, 210}, {2741, 220}}, 12};
    const SubsetData subset1{1, {1, 0}, {{2750, 230}}, 13};

    auto write_subset = [&](const SubsetData& row) {
        bits.write(row.outer_factor, 8);
        bits.write(row.inner_factors[0], 16);
        for (std::size_t i = 0; i < row.inner_factors[0]; ++i) {
            bits.write(row.blocks[i].first, 12);
            bits.write(row.blocks[i].second, 9);
        }
        bits.write(row.inner_factors[1], 16);
        for (std::size_t i = row.inner_factors[0]; i < row.blocks.size(); ++i) {
            bits.write(row.blocks[i].first, 12);
            bits.write(row.blocks[i].second, 9);
        }
        bits.write(row.hour, 5);
    };
    write_subset(subset0);
    write_subset(subset1);

    const std::vector<std::uint8_t> data = bits.finish();
    const std::vector<std::uint32_t> descriptors = {
        101000, 31001, 102000, 31002, 12001, 11001, 4004};
    BuiltMessage built = make_message(descriptors, data, 2, false);
    bufr::DecodeResult result = bufr::decode_all(as_bytes(built.bytes), registry);
    CHECK_EQ(result.report.status, bufr::StreamReport::Status::Ok);
    CHECK_EQ(result.errors.size(), 0U);
    CHECK_EQ(result.messages.size(), 1U);
    const bufr::Message& message = result.messages[0];
    CHECK_EQ(message.subsets[0].fields.size(), 14U);
    CHECK_EQ(message.subsets[1].fields.size(), 5U);

    const std::vector<std::uint32_t> expected0 = {
        31001, 31002, 12001, 11001, 12001, 11001, 12001, 11001,
        31002, 12001, 11001, 12001, 11001, 4004};
    const std::vector<std::uint32_t> expected1 = {31001, 31002, 12001, 11001, 4004};
    for (std::size_t i = 0; i < expected0.size(); ++i)
        CHECK_EQ(message.subsets[0].fields[i].descriptor, expected0[i]);
    for (std::size_t i = 0; i < expected1.size(); ++i)
        CHECK_EQ(message.subsets[1].fields[i].descriptor, expected1[i]);
    CHECK_EQ(message.subsets[0].fields[0].raw, 2U);
    CHECK_EQ(message.subsets[0].fields[1].raw, 3U);
    CHECK_EQ(message.subsets[0].fields[8].raw, 2U);
    CHECK_EQ(message.subsets[1].fields[0].raw, 1U);
    CHECK_EQ(message.subsets[1].fields[1].raw, 1U);
    CHECK(std::abs(message.subsets[0].fields[2].value - 273.0) < 1e-10);
    CHECK_EQ(message.subsets[0].fields[3].value, 180.0);
    CHECK_EQ(message.subsets[1].fields[3].value, 230.0);

    check_chunk_equivalence(built.bytes, registry, result);
}

void write_compressed_column(BitWriter& writer, unsigned width,
                            const std::vector<std::uint64_t>& values,
                            const std::vector<bool>& missing) {
    const std::uint32_t count = static_cast<std::uint32_t>(values.size());
    bool all_missing = true;
    bool all_equal = true;
    for (std::uint32_t i = 0; i < count; ++i) {
        all_missing = all_missing && missing[i];
        all_equal = all_equal && !missing[i] && values[i] == values[0];
    }
    if (all_missing) {
        writer.write(std::numeric_limits<std::uint64_t>::max() >> (64 - width), width);
        writer.write(0, 6);
        return;
    }
    if (all_equal) {
        writer.write(values[0], width);
        writer.write(0, 6);
        return;
    }

    std::uint64_t minimum = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t maximum_difference = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!missing[i]) minimum = std::min(minimum, values[i]);
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!missing[i]) maximum_difference = std::max(maximum_difference, values[i] - minimum);
    }
    unsigned increment_bits = 1;
    while ((std::uint64_t(1) << increment_bits) <= maximum_difference) ++increment_bits;
    ++increment_bits;
    CHECK(increment_bits <= 63U);

    writer.write(minimum, width);
    writer.write(increment_bits, 6);
    const std::uint64_t missing_increment = std::uint64_t(1) << increment_bits;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (missing[i]) writer.write(missing_increment - 1, increment_bits);
        else writer.write(values[i] - minimum, increment_bits);
    }
}

void test_compressed_columns() {
    bufr::TableRegistry registry = make_registry();
    constexpr std::uint32_t subsets = 4;
    BitWriter bits;

    write_compressed_column(bits, 8, {10, 11, 12, 13}, {false, false, false, false});
    write_compressed_column(bits, 12, {2731, 2732, 2733, 2734},
                            {false, false, false, false});
    write_compressed_column(bits, 15, {12990, 13000, 13010, 0},
                            {false, false, false, true});
    write_compressed_column(bits, 12, {0, 0, 0, 0}, {true, true, true, true});

    const std::vector<std::uint8_t> data = bits.finish();
    const std::vector<std::uint32_t> descriptors = {63001, 12001, 5002, 63002};
    BuiltMessage built = make_message(descriptors, data, subsets, true);
    bufr::DecodeResult result = bufr::decode_all(as_bytes(built.bytes), registry);
    CHECK_EQ(result.report.status, bufr::StreamReport::Status::Ok);
    CHECK_EQ(result.errors.size(), 0U);
    CHECK_EQ(result.messages.size(), 1U);
    const bufr::Message& message = result.messages[0];
    CHECK_EQ(message.info.compressed, true);
    CHECK_EQ(message.subsets.size(), 4U);
    for (std::uint32_t subset = 0; subset < 4; ++subset) {
        CHECK_EQ(message.subsets[subset].fields.size(), 4U);
        CHECK_EQ(message.subsets[subset].fields[0].compressed, true);
        CHECK_EQ(message.subsets[subset].fields[0].raw, 10U + subset);
        CHECK_EQ(message.subsets[subset].fields[1].raw, 2731U + subset);
        CHECK(std::abs(message.subsets[subset].fields[1].value -
                       static_cast<double>(2731U + subset) / 10.0) < 1e-10);
    }
    CHECK_EQ(message.subsets[0].fields[2].raw, 12990U);
    CHECK(std::abs(message.subsets[0].fields[2].value - 39.9) < 1e-10);
    CHECK_EQ(message.subsets[2].fields[2].raw, 13010U);
    CHECK(std::abs(message.subsets[2].fields[2].value - 40.1) < 1e-10);
    CHECK_EQ(message.subsets[3].fields[2].missing, true);
    CHECK_EQ(message.subsets[3].fields[2].raw, 32767U);
    for (std::uint32_t subset = 0; subset < 4; ++subset) {
        CHECK_EQ(message.subsets[subset].fields[3].missing, true);
        CHECK_EQ(message.subsets[subset].fields[3].raw, 4095U);
    }
    check_chunk_equivalence(built.bytes, registry, result);
}

void test_compressed_replication() {
    bufr::TableRegistry registry = make_registry();
    constexpr std::uint32_t subsets = 3;
    BitWriter bits;

    write_compressed_column(bits, 8, {1, 2, 3}, {false, false, false});
    write_compressed_column(bits, 12, {100, 101, 102}, {false, false, false});
    write_compressed_column(bits, 8, {4, 5, 6}, {false, false, false});
    write_compressed_column(bits, 12, {7, 8, 9}, {false, false, false});

    const std::vector<std::uint8_t> data = bits.finish();
    const std::vector<std::uint32_t> descriptors = {102002, 63001, 63002};
    BuiltMessage built = make_message(descriptors, data, subsets, true);
    bufr::DecodeResult result = bufr::decode_all(as_bytes(built.bytes), registry);
    CHECK_EQ(result.report.status, bufr::StreamReport::Status::Ok);
    CHECK_EQ(result.errors.size(), 0U);
    if (result.messages.empty()) return;
    const bufr::Message& message = result.messages[0];
    for (std::uint32_t subset = 0; subset < 3; ++subset) {
        CHECK_EQ(message.subsets[subset].fields.size(), 4U);
        CHECK_EQ(message.subsets[subset].fields[0].descriptor, 63001U);
        CHECK_EQ(message.subsets[subset].fields[1].descriptor, 63002U);
        CHECK_EQ(message.subsets[subset].fields[2].descriptor, 63001U);
        CHECK_EQ(message.subsets[subset].fields[3].descriptor, 63002U);
        CHECK_EQ(message.subsets[subset].fields[0].raw, subset + 1U);
        CHECK_EQ(message.subsets[subset].fields[2].raw, subset + 4U);
    }
    check_chunk_equivalence(built.bytes, registry, result);

    BitWriter delayed_bits;
    write_compressed_column(delayed_bits, 8, {2, 2, 2}, {false, false, false});
    write_compressed_column(delayed_bits, 8, {10, 11, 12}, {false, false, false});
    write_compressed_column(delayed_bits, 8, {20, 21, 22}, {false, false, false});
    const std::vector<std::uint8_t> delayed_data = delayed_bits.finish();
    BuiltMessage delayed =
        make_message({101000, 31001, 63001}, delayed_data, subsets, true);
    bufr::DecodeResult delayed_result = bufr::decode_all(as_bytes(delayed.bytes), registry);
    CHECK_EQ(delayed_result.report.status, bufr::StreamReport::Status::Ok);
    CHECK_EQ(delayed_result.errors.size(), 0U);
    const bufr::Message& delayed_message = delayed_result.messages[0];
    for (std::uint32_t subset = 0; subset < 3; ++subset) {
        CHECK_EQ(delayed_message.subsets[subset].fields.size(), 3U);
        CHECK_EQ(delayed_message.subsets[subset].fields[0].descriptor, 31001U);
        CHECK_EQ(delayed_message.subsets[subset].fields[0].raw, 2U);
        CHECK_EQ(delayed_message.subsets[subset].fields[1].raw, subset + 10U);
        CHECK_EQ(delayed_message.subsets[subset].fields[2].raw, subset + 20U);
    }
    check_chunk_equivalence(delayed.bytes, registry, delayed_result);
}

void test_dynamic_reference_operator() {
    bufr::TableRegistry registry = make_registry();
    BitWriter bits;

    const std::uint64_t negative_reference_encoded = 32768U + 12345U;
    bits.write(negative_reference_encoded, 16);
    bits.write(100, 12);
    bits.write(50, 12);

    BuiltMessage built =
        make_message({203016, 63002, 203000, 63002}, bits.finish(), 1, false);
    bufr::DecodeResult result = bufr::decode_all(as_bytes(built.bytes), registry);
    CHECK_EQ(result.report.status, bufr::StreamReport::Status::Ok);
    CHECK_EQ(result.errors.size(), 0U);
    CHECK_EQ(result.messages.size(), 1U);
    const bufr::Message& message = result.messages[0];
    CHECK_EQ(message.subsets[0].fields.size(), 3U);

    const bufr::Field& reference_field = message.subsets[0].fields[0];
    CHECK_EQ(reference_field.descriptor, 203016U);
    CHECK_EQ(reference_field.width_bits, 16U);
    CHECK_EQ(reference_field.raw, negative_reference_encoded);
    CHECK_EQ(reference_field.value, -12345.0);

    const bufr::Field& changed = message.subsets[0].fields[1];
    CHECK_EQ(changed.descriptor, 63002U);
    CHECK_EQ(changed.reference, -12345LL);
    CHECK_EQ(changed.raw, 100U);
    CHECK_EQ(changed.value, -12245.0);

    const bufr::Field& cancelled = message.subsets[0].fields[2];
    CHECK_EQ(cancelled.descriptor, 63002U);
    CHECK_EQ(cancelled.reference, 100LL);
    CHECK_EQ(cancelled.raw, 50U);
    CHECK_EQ(cancelled.value, 150.0);

    check_chunk_equivalence(built.bytes, registry, result);
}

void test_stream_shapes_and_errors() {
    bufr::TableRegistry registry = make_registry();

    bufr::DecodeResult empty = bufr::decode_all({}, registry);
    CHECK_EQ(empty.report.status, bufr::StreamReport::Status::Empty);
    CHECK_EQ(empty.messages.size(), 0U);
    CHECK_EQ(empty.errors.size(), 0U);

    BuiltMessage zero = make_message({4002}, {}, 0, false);
    bufr::DecodeResult zero_result = bufr::decode_all(as_bytes(zero.bytes), registry);
    CHECK_EQ(zero_result.report.status, bufr::StreamReport::Status::ZeroSubsets);
    CHECK_EQ(zero_result.messages.size(), 1U);
    CHECK_EQ(zero_result.messages[0].zero_subsets, true);
    CHECK_EQ(zero_result.messages[0].subsets.size(), 0U);

    BitWriter one_field;
    one_field.write(12, 4);
    BuiltMessage good = make_message({4002}, one_field.finish(), 1, false);
    bufr::DecodeResult good_result = bufr::decode_all(as_bytes(good.bytes), registry);
    CHECK_EQ(good_result.report.status, bufr::StreamReport::Status::Ok);
    CHECK_EQ(good_result.messages[0].subsets[0].fields[0].raw, 12U);

    std::vector<std::uint8_t> truncated(good.bytes.begin(), good.bytes.end() - 5);
    bufr::DecodeResult truncated_result = bufr::decode_all(as_bytes(truncated), registry);
    CHECK_EQ(truncated_result.report.status, bufr::StreamReport::Status::Truncated);
    bool saw_truncation = false;
    for (const bufr::DecodeError& error : truncated_result.errors) {
        if (error.code == bufr::ErrorCode::TruncatedStream) {
            saw_truncation = true;
            CHECK_EQ(error.offset, truncated.size());
        }
    }
    CHECK(saw_truncation);

    std::vector<std::uint8_t> bad_edition = good.bytes;
    bad_edition[7] = 3;
    bufr::DecodeResult edition_result = bufr::decode_all(as_bytes(bad_edition), registry);
    CHECK(!edition_result.errors.empty());
    CHECK_EQ(edition_result.errors[0].code, bufr::ErrorCode::UnsupportedEdition);
    CHECK_EQ(edition_result.errors[0].offset, 7U);

    std::vector<std::uint8_t> bad_tail = good.bytes;
    const std::size_t tail_offset = bad_tail.size() - 4;
    bad_tail[tail_offset] = '0';
    bufr::DecodeResult tail_result = bufr::decode_all(as_bytes(bad_tail), registry);
    bool saw_tail = false;
    for (const bufr::DecodeError& error : tail_result.errors) {
        if (error.code == bufr::ErrorCode::BadTailMarker) {
            saw_tail = true;
            CHECK_EQ(error.offset, tail_offset);
        }
    }
    CHECK(saw_tail);

    const std::vector<std::uint8_t> undefined_bytes = [] {
        BitWriter data;
        data.write(1, 8);
        return make_message({63099}, data.finish(), 1, false).bytes;
    }();
    std::size_t undefined_offset = std::string::npos;
    for (std::size_t i = 0; i + 1 < undefined_bytes.size(); ++i) {
        if (undefined_bytes[i] == 0x3F && undefined_bytes[i + 1] == 0x63) {
            undefined_offset = i;
            break;
        }
    }
    CHECK(undefined_offset != std::string::npos);
    bufr::DecodeResult undefined_result =
        bufr::decode_all(as_bytes(undefined_bytes), registry);
    bool saw_undefined = false;
    for (const bufr::DecodeError& error : undefined_result.errors) {
        if (error.code == bufr::ErrorCode::UndefinedDescriptor) {
            saw_undefined = true;
            CHECK_EQ(error.offset, undefined_offset);
        }
    }
    CHECK(saw_undefined);

    std::vector<std::uint8_t> recovery_stream = bad_edition;
    recovery_stream.insert(recovery_stream.end(), good.bytes.begin(), good.bytes.end());
    bufr::DecodeResult recovery_result =
        bufr::decode_all(as_bytes(recovery_stream), registry);
    CHECK_EQ(recovery_result.messages.size(), 1U);
    CHECK_EQ(recovery_result.messages[0].subsets[0].fields[0].raw, 12U);
    bool recovered_edition_error = false;
    for (const bufr::DecodeError& error : recovery_result.errors) {
        if (error.code == bufr::ErrorCode::UnsupportedEdition && error.offset == 7U)
            recovered_edition_error = true;
    }
    CHECK(recovered_edition_error);
    auto [chunk_sink, chunk_report] = decode_chunks(recovery_stream, registry, 7);
    CHECK_EQ(chunk_sink.messages.size(), 1U);
    CHECK_EQ(chunk_sink.messages[0].subsets[0].fields[0].raw, 12U);

    bufr::CollectingSink length_sink;
    std::vector<std::uint8_t> length_conflict = good.bytes;
    const std::uint32_t wrong_total = static_cast<std::uint32_t>(length_conflict.size() + 4);
    length_conflict[4] = static_cast<std::uint8_t>((wrong_total >> 16) & 0xFF);
    length_conflict[5] = static_cast<std::uint8_t>((wrong_total >> 8) & 0xFF);
    length_conflict[6] = static_cast<std::uint8_t>(wrong_total & 0xFF);
    length_conflict.insert(length_conflict.end(), {0, 0, 0, 0});
    bufr::detail::DecodeOutcome length_outcome = bufr::detail::decode_message(
        std::span<const std::uint8_t>(length_conflict.data(), length_conflict.size()),
        0, registry, length_sink, bufr::DecodeOptions{});
    CHECK_EQ(length_outcome.error.code, bufr::ErrorCode::LengthMismatch);
    CHECK_EQ(length_outcome.error.offset, 4U);
}

} // namespace

int main() {
    test_uncompressed_template_and_operators();
    test_nested_delayed_replication();
    test_compressed_columns();
    test_compressed_replication();
    test_dynamic_reference_operator();
    test_stream_shapes_and_errors();

    if (g_failures == 0) {
        std::cout << "bufr_selftest: all tests passed\n";
        return 0;
    }
    std::cerr << "bufr_selftest: " << g_failures << " check(s) failed\n";
    return 1;
}
