#include "matstream/matstream.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

using namespace matstream;

namespace {

class Builder {
public:
    explicit Builder(bool little) : little_(little) {
        bytes_.assign(kHeaderSize, 0);
        bytes_[0] = 'M';
        bytes_[1] = 'A';
        bytes_[2] = 'T';
        bytes_[3] = 'L';
        bytes_[4] = 'A';
        bytes_[5] = 'B';
        bytes_[6] = ' ';
        bytes_[7] = '5';
        bytes_[8] = '.';
        bytes_[9] = '0';
        if (little_) {
            bytes_[124] = 0x00;
            bytes_[125] = 0x01;
            bytes_[126] = 'I';
            bytes_[127] = 'M';
        } else {
            bytes_[124] = 0x01;
            bytes_[125] = 0x00;
            bytes_[126] = 'M';
            bytes_[127] = 'I';
        }
    }

    void append_u16(std::vector<std::uint8_t>& out, std::uint16_t value) const {
        if (little_) {
            out.push_back(static_cast<std::uint8_t>(value));
            out.push_back(static_cast<std::uint8_t>(value >> 8));
        } else {
            out.push_back(static_cast<std::uint8_t>(value >> 8));
            out.push_back(static_cast<std::uint8_t>(value));
        }
    }

    void append_u32(std::vector<std::uint8_t>& out, std::uint32_t value) const {
        if (little_) {
            for (int i = 0; i < 4; ++i) {
                out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
            }
        } else {
            for (int i = 3; i >= 0; --i) {
                out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
            }
        }
    }

    void append_u64(std::vector<std::uint8_t>& out, std::uint64_t value) const {
        if (little_) {
            for (int i = 0; i < 8; ++i) {
                out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
            }
        } else {
            for (int i = 7; i >= 0; --i) {
                out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
            }
        }
    }

    std::vector<std::uint8_t> u32_data(
        const std::vector<std::uint32_t>& values) const {
        std::vector<std::uint8_t> out;
        for (std::uint32_t value : values) {
            append_u32(out, value);
        }
        return out;
    }

    std::vector<std::uint8_t> i32_data(
        const std::vector<std::int32_t>& values) const {
        std::vector<std::uint8_t> out;
        for (std::int32_t value : values) {
            append_u32(out, static_cast<std::uint32_t>(value));
        }
        return out;
    }

    std::vector<std::uint8_t> double_data(
        const std::vector<double>& values) const {
        std::vector<std::uint8_t> out;
        for (double value : values) {
            std::uint64_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            append_u64(out, bits);
        }
        return out;
    }

    std::vector<std::uint8_t> name_data(const std::string& name) const {
        std::vector<std::uint8_t> out(name.begin(), name.end());
        out.push_back(0);
        return out;
    }

    std::vector<std::uint8_t> element(ElementType type,
                                      const std::vector<std::uint8_t>& data,
                                      bool prefer_small = false) const {
        std::vector<std::uint8_t> out;
        if (prefer_small && data.size() <= 4 && !data.empty()) {
            append_u16(out, static_cast<std::uint16_t>(type));
            append_u16(out, static_cast<std::uint16_t>(data.size()));
            out.insert(out.end(), data.begin(), data.end());
            out.resize(8, 0);
            return out;
        }
        append_u32(out, static_cast<std::uint32_t>(type));
        append_u32(out, static_cast<std::uint32_t>(data.size()));
        out.insert(out.end(), data.begin(), data.end());
        while (out.size() % 8 != 0) {
            out.push_back(0);
        }
        return out;
    }

    std::vector<std::uint8_t> matrix(
        MatrixClass cls, const std::vector<std::uint32_t>& dimensions,
        const std::string& name,
        const std::vector<std::vector<std::uint8_t>>& children,
        bool complex = false, std::uint32_t nzmax = 0,
        bool small_data = true) const {
        std::vector<std::uint8_t> payload;
        std::vector<std::uint32_t> flags_words;
        flags_words.push_back(static_cast<std::uint32_t>(cls) |
                              (complex ? 0x0800u : 0u));
        flags_words.push_back(nzmax);
        const auto flags = element(ElementType::uint32,
                                   u32_data(flags_words), false);
        payload.insert(payload.end(), flags.begin(), flags.end());

        const auto dims = element(ElementType::int32,
                                  u32_data(dimensions), false);
        payload.insert(payload.end(), dims.begin(), dims.end());

        const auto name_element =
            element(ElementType::int8, name_data(name), true);
        payload.insert(payload.end(), name_element.begin(), name_element.end());

        for (const auto& child : children) {
            payload.insert(payload.end(), child.begin(), child.end());
        }
        (void)small_data;
        return element(ElementType::matrix, payload, false);
    }

    std::vector<std::uint8_t> scalar_double(const std::string& name,
                                            double value) const {
        const auto data = element(ElementType::double_,
                                  double_data({value}), false);
        return matrix(MatrixClass::double_, {1, 1}, name, {data});
    }

    std::vector<std::uint8_t> scalar_int32(const std::string& name,
                                           std::int32_t value) const {
        const auto data = element(ElementType::int32, i32_data({value}), true);
        return matrix(MatrixClass::int32, {1, 1}, name, {data});
    }

    std::vector<std::uint8_t> uint8_matrix_for_test() const {
        return matrix(
            MatrixClass::uint8, {1, 3}, "u",
            {element(ElementType::uint8, {0x11, 0x22, 0x33}, false)});
    }

    std::vector<std::uint8_t> sparse_matrix(
        const std::string& name, std::uint32_t rows, std::uint32_t cols,
        const std::vector<std::int32_t>& ir,
        const std::vector<std::int32_t>& jc,
        const std::vector<double>& pr,
        const std::vector<double>& pi) const {
        const bool complex = !pi.empty();
        const std::uint32_t nzmax =
            static_cast<std::uint32_t>(std::max<std::size_t>(ir.size(), pr.size()));
        std::vector<std::vector<std::uint8_t>> children;
        children.push_back(element(ElementType::int32, i32_data(ir), true));
        children.push_back(element(ElementType::int32, i32_data(jc), true));
        children.push_back(element(ElementType::double_, double_data(pr), false));
        if (complex) {
            children.push_back(
                element(ElementType::double_, double_data(pi), false));
        }
        return matrix(MatrixClass::sparse, {rows, cols}, name, children,
                      complex, nzmax);
    }

    std::vector<std::uint8_t> struct_matrix(
        const std::string& name, const std::vector<std::uint32_t>& dims,
        const std::vector<std::string>& fields,
        const std::vector<std::vector<std::uint8_t>>& values) const {
        const std::uint32_t field_length = 8;
        std::vector<std::uint8_t> names;
        for (const auto& field : fields) {
            std::vector<std::uint8_t> one(field.begin(), field.end());
            one.resize(field_length, 0);
            names.insert(names.end(), one.begin(), one.end());
        }
        std::vector<std::vector<std::uint8_t>> children;
        children.push_back(
            element(ElementType::int32,
                    i32_data({static_cast<std::int32_t>(field_length)}), true));
        children.push_back(element(ElementType::int8, names, false));
        for (const auto& value : values) {
            children.push_back(value);
        }
        return matrix(MatrixClass::struct_, dims, name, children, false, 0);
    }

    const std::vector<std::uint8_t>& bytes() const { return bytes_; }

private:
    bool little_;
    std::vector<std::uint8_t> bytes_;
};

std::string hex_bytes(const std::uint8_t* data, std::size_t size) {
    std::ostringstream out;
    out << std::hex;
    for (std::size_t i = 0; i < size; ++i) {
        if (i != 0) out << ':';
        out << static_cast<unsigned>(data[i]);
    }
    return out.str();
}

std::vector<std::uint8_t> add_header(const Builder& builder,
                                     std::vector<std::uint8_t> matrix) {
    std::vector<std::uint8_t> result = builder.bytes();
    result.insert(result.end(), matrix.begin(), matrix.end());
    return result;
}

struct ParseRun {
    std::vector<std::string> log;
    bool ok = false;
    std::optional<ParseError> error;
};

std::string format_event(const Event& event) {
    std::ostringstream out;
    out << static_cast<unsigned>(event.kind) << '|' << event.ordinal << '|'
        << event.offset << '|' << event.depth << '|';
    std::visit(
        [&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, FileHeaderEvent>) {
                out << static_cast<unsigned>(value.endianness) << ':'
                    << value.version << ':' << value.descriptive_text;
            } else if constexpr (std::is_same_v<T, MatrixBeginEvent>) {
                out << value.tag_offset << ':' << value.data_offset << ':'
                    << value.payload_size << ':' << value.depth << ':'
                    << value.top_level;
            } else if constexpr (std::is_same_v<T, ArrayFlagsEvent>) {
                out << value.flags << ':'
                    << static_cast<unsigned>(value.matrix_class) << ':'
                    << value.complex << ':' << value.logical << ':'
                    << value.global << ':' << value.nzmax;
            } else if constexpr (std::is_same_v<T, DimensionsEvent>) {
                for (auto dim : value.dimensions) out << dim << ',';
                out << ':' << value.element_count;
            } else if constexpr (std::is_same_v<T, ArrayNameEvent>) {
                out << value.name;
            } else if constexpr (std::is_same_v<T, NumericChunkEvent>) {
                out << static_cast<unsigned>(value.role) << ':'
                    << static_cast<unsigned>(value.element_type) << ':'
                    << value.first_element << ':' << value.count << ':'
                    << value.source_bytes << ':'
                    << hex_bytes(static_cast<const std::uint8_t*>(value.data),
                                 static_cast<std::size_t>(value.source_bytes));
            } else if constexpr (std::is_same_v<T, SparseIndexChunkEvent>) {
                out << static_cast<unsigned>(value.role) << ':'
                    << static_cast<unsigned>(value.element_type) << ':'
                    << value.first_element << ':' << value.count << ':'
                    << value.source_bytes << ':'
                    << hex_bytes(static_cast<const std::uint8_t*>(value.data),
                                 static_cast<std::size_t>(value.source_bytes));
            } else if constexpr (std::is_same_v<T, CellElementEvent>) {
                out << value.index << ':' << value.cell_count;
            } else if constexpr (std::is_same_v<T, StructFieldTableEvent>) {
                out << value.field_name_length << ':' << value.field_count << ':'
                    << value.struct_element_count << ':'
                    << hex_bytes(value.names,
                                 static_cast<std::size_t>(value.names_size));
            } else if constexpr (std::is_same_v<T, StructFieldEvent>) {
                out << value.value_index << ':'
                    << value.struct_element_index << ':' << value.field_index
                    << ':' << value.name;
            } else if constexpr (std::is_same_v<T, MatrixEndEvent>) {
                out << value.tag_offset << ':' << value.data_offset << ':'
                    << value.payload_size;
            } else if constexpr (std::is_same_v<T, ErrorEvent>) {
                out << static_cast<unsigned>(value.code) << ':' << value.offset
                    << ':' << value.message;
            }
        },
        event.data);
    return out.str();
}

ParseRun run_parse(const std::vector<std::uint8_t>& bytes,
                   ParserConfig config,
                   const std::vector<std::size_t>& chunk_sizes) {
    ParseRun run;
    StreamParser parser(
        [&](const Event& event) {
            run.log.push_back(format_event(event));
            return true;
        },
        config);

    if (chunk_sizes.empty()) {
        if (!bytes.empty()) parser.feed(bytes.data(), bytes.size());
    } else {
        std::size_t offset = 0;
        std::size_t chunk_index = 0;
        while (offset < bytes.size()) {
            const std::size_t chunk =
                std::max<std::size_t>(1, chunk_sizes[chunk_index % chunk_sizes.size()]);
            const std::size_t take = std::min(chunk, bytes.size() - offset);
            parser.feed(bytes.data() + offset, take);
            offset += take;
            ++chunk_index;
        }
    }
    run.ok = parser.finish();
    run.error = parser.error();
    return run;
}

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require_log_equal(const ParseRun& expected, const ParseRun& actual,
                       const std::string& context) {
    require(expected.log == actual.log, context + ": event logs differ");
}

std::vector<std::uint8_t> full_fixture(bool little) {
    Builder builder(little);
    const auto int_matrix = builder.scalar_int32("answer", 0x12345678);
    const std::vector<double> real_values = {1.5, -2.25, 3.0, 7.125};
    const std::vector<double> imag_values = {4.5, 5.25, -6.0, 8.0};
    const std::vector<std::vector<std::uint8_t>> complex_children = {
        builder.element(ElementType::double_, builder.double_data(real_values), false),
        builder.element(ElementType::double_, builder.double_data(imag_values), false)};
    const auto complex_matrix = builder.matrix(
        MatrixClass::double_, {2, 2}, "complex", complex_children, true);

    const auto cell = builder.matrix(
        MatrixClass::cell, {1, 2}, "cell",
        {builder.scalar_double("c0", 10.25),
         builder.matrix(MatrixClass::cell, {1, 1}, "inner",
                        {builder.scalar_int32("deep", -9)})});

    const auto uint8_matrix =
        builder.matrix(MatrixClass::uint8, {1, 3}, "tiny",
                       {builder.element(ElementType::uint8,
                                        {0x11, 0x22, 0x33}, false)});

    const auto sparse =
        builder.sparse_matrix("sp", 3, 2, {0, 2}, {0, 1, 2},
                              {1.5, 2.5}, {3.5, 4.5});

    const auto struct_matrix = builder.struct_matrix(
        "st", {1, 2}, {"alpha", "beta"},
        {builder.scalar_double("v0", 1.0),
         builder.scalar_double("v1", 2.0),
         builder.scalar_double("v2", 3.0),
         builder.scalar_double("v3", 4.0)});

    const std::vector<std::vector<std::uint8_t>> matrices = {
        int_matrix, complex_matrix, cell, uint8_matrix, sparse, struct_matrix};
    std::vector<std::uint8_t> result = builder.bytes();
    for (const auto& matrix : matrices) {
        result.insert(result.end(), matrix.begin(), matrix.end());
    }
    return result;
}

std::vector<std::uint8_t> locate_and_mutate(
    std::vector<std::uint8_t> bytes, const std::vector<std::uint8_t>& pattern,
    std::size_t offset_in_pattern, std::uint8_t value) {
    const auto it = std::search(bytes.begin(), bytes.end(), pattern.begin(),
                                pattern.end());
    require(it != bytes.end(), "fixture pattern not found");
    const std::size_t position =
        static_cast<std::size_t>(std::distance(bytes.begin(), it)) +
        offset_in_pattern;
    bytes[position] = value;
    return bytes;
}

void test_split_invariance() {
    ParserConfig config;
    config.numeric_chunk_bytes = 16;

    auto check_fixture = [&](bool little) {
        const auto bytes = full_fixture(little);
        const ParseRun one_shot = run_parse(bytes, config, {});
        require(one_shot.ok, "one-shot fixture did not parse");

        const ParseRun bytewise = run_parse(bytes, config, {1});
        require(bytewise.ok, "one-byte chunks failed");
        require_log_equal(one_shot, bytewise, "one-byte chunks");

        for (std::size_t size = 2; size <= 23; ++size) {
            const ParseRun chunked = run_parse(bytes, config, {size});
            require(chunked.ok, "fixed chunk size failed");
            require_log_equal(one_shot, chunked,
                              "fixed chunk size " + std::to_string(size));
        }

        for (std::size_t cut = 0; cut <= bytes.size(); ++cut) {
            const std::vector<std::size_t> chunks = {cut, bytes.size() - cut};
            const ParseRun split = run_parse(bytes, config, chunks);
            require(split.ok, "cut at " + std::to_string(cut) + " failed");
            require_log_equal(one_shot, split,
                              "single cut at " + std::to_string(cut));
        }
    };
    check_fixture(true);
    check_fixture(false);
}

void test_values_and_big_endian() {
    ParserConfig config;
    config.numeric_chunk_bytes = 24;
    for (bool little : {true, false}) {
        const auto bytes = full_fixture(little);
        std::vector<double> real;
        std::vector<double> imag;
        std::vector<double> sparse_real;
        std::vector<double> sparse_imag;
        std::vector<std::int32_t> int_values;
        std::vector<std::uint8_t> byte_values;
        std::vector<std::int64_t> ir;
        std::vector<std::int64_t> jc;
        std::vector<std::string> names;
        StreamParser parser(
            [&](const Event& event) {
                while (names.size() <= event.depth) names.emplace_back();
                if (event.kind == EventKind::array_name) {
                    names[event.depth] =
                        std::get<ArrayNameEvent>(event.data).name;
                    return true;
                }
                if (event.kind != EventKind::numeric_chunk) return true;
                const auto& chunk = std::get<NumericChunkEvent>(event.data);
                if (event.depth >= names.size()) return true;
                if (chunk.element_type == ElementType::int32 &&
                    (names[event.depth] == "answer" ||
                     names[event.depth] == "deep")) {
                    const std::int32_t* values = chunk.values<std::int32_t>();
                    for (std::uint64_t i = 0; i < chunk.count; ++i) {
                        int_values.push_back(values[i]);
                    }
                    return true;
                }
                if (chunk.element_type == ElementType::uint8 &&
                    names[event.depth] == "tiny") {
                    const std::uint8_t* values = chunk.values<std::uint8_t>();
                    for (std::uint64_t i = 0; i < chunk.count; ++i) {
                        byte_values.push_back(values[i]);
                    }
                    return true;
                }
                if (chunk.element_type != ElementType::double_) return true;
                const double* values = chunk.values<double>();
                if (chunk.role == NumericRole::sparse_real &&
                    names[event.depth] == "sp") {
                    for (std::uint64_t i = 0; i < chunk.count; ++i) {
                        sparse_real.push_back(values[i]);
                    }
                }
                if (chunk.role == NumericRole::sparse_imag &&
                    names[event.depth] == "sp") {
                    for (std::uint64_t i = 0; i < chunk.count; ++i) {
                        sparse_imag.push_back(values[i]);
                    }
                }
                if (chunk.role == NumericRole::matrix_real &&
                    names[event.depth] == "complex") {
                    for (std::uint64_t i = 0; i < chunk.count; ++i) {
                        real.push_back(values[i]);
                    }
                }
                if (chunk.role == NumericRole::matrix_imag &&
                    names[event.depth] == "complex") {
                    for (std::uint64_t i = 0; i < chunk.count; ++i) {
                        imag.push_back(values[i]);
                    }
                }
                return true;
            },
            config);
        StreamParser index_parser(
            [&](const Event& event) {
                if (event.kind != EventKind::sparse_index_chunk) return true;
                const auto& chunk =
                    std::get<SparseIndexChunkEvent>(event.data);
                const std::int32_t* values = chunk.values<std::int32_t>();
                auto& destination =
                    chunk.role == SparseIndexRole::row_indices ? ir : jc;
                for (std::uint64_t i = 0; i < chunk.count; ++i) {
                    destination.push_back(values[i]);
                }
                return true;
            },
            config);
        parser.feed(bytes.data(), bytes.size());
        require(parser.finish(), "endian fixture failed");
        index_parser.feed(bytes.data(), bytes.size());
        require(index_parser.finish(), "index endian fixture failed");

        const std::vector<double> expected_real = {1.5, -2.25, 3.0, 7.125};
        const std::vector<double> expected_imag = {4.5, 5.25, -6.0, 8.0};
        require(real == expected_real, "complex real values decoded incorrectly");
        require(imag == expected_imag, "complex imaginary values decoded incorrectly");
        require((sparse_real == std::vector<double>{1.5, 2.5}),
                "sparse real values decoded incorrectly");
        require((sparse_imag == std::vector<double>{3.5, 4.5}),
                "sparse imaginary values decoded incorrectly");
        require((int_values == std::vector<std::int32_t>{0x12345678, -9}),
                "small int32 values decoded incorrectly");
        require((byte_values == std::vector<std::uint8_t>{0x11, 0x22, 0x33}),
                "uint8 values decoded incorrectly");
        require((ir == std::vector<std::int64_t>{0, 2}),
                "sparse row indices decoded incorrectly");
        require((jc == std::vector<std::int64_t>{0, 1, 2}),
                "sparse column pointers decoded incorrectly");
    }
}

std::size_t find_offset(const std::vector<std::uint8_t>& bytes,
                        const std::vector<std::uint8_t>& pattern) {
    const auto it = std::search(bytes.begin(), bytes.end(), pattern.begin(),
                                pattern.end());
    require(it != bytes.end(), "fixture pattern not found");
    return static_cast<std::size_t>(std::distance(bytes.begin(), it));
}

void put_u32_le(std::vector<std::uint8_t>& bytes, std::size_t offset,
                std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        bytes[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
    }
}

void expect_error(const std::vector<std::uint8_t>& bytes,
                  const ParserConfig& config, ErrorCode code,
                  std::optional<std::uint64_t> offset,
                  const std::string& context) {
    const ParseRun run = run_parse(bytes, config, {});
    require(!run.ok, context + ": malformed fixture unexpectedly parsed");
    require(run.error.has_value(), context + ": no ParseError was recorded");
    if (run.error->code != code) {
        std::cerr << context << ": got " << to_string(run.error->code)
                  << " at " << run.error->offset << " "
                  << run.error->message << '\n';
    }
    require(run.error->code == code, context + ": wrong error code");
    if (offset.has_value()) {
        require(run.error->offset == *offset,
                context + ": expected offset " + std::to_string(*offset) +
                    ", got " + std::to_string(run.error->offset));
    }
}

void test_errors() {
    {
        Builder builder(true);
        std::vector<std::uint8_t> bytes = builder.bytes();
        bytes[124] = 2;
        expect_error(bytes, {}, ErrorCode::invalid_version, 124u,
                     "invalid version");
    }
    {
        Builder builder(true);
        std::vector<std::uint8_t> bytes = builder.bytes();
        bytes[126] = 'X';
        expect_error(bytes, {}, ErrorCode::invalid_endian_marker, 126u,
                     "invalid endian marker");
    }
    {
        Builder builder(true);
        std::vector<std::uint8_t> bytes =
            add_header(builder, builder.scalar_double("x", 1.0));
        put_u32_le(bytes, 140, 1000);
        expect_error(bytes, {}, ErrorCode::element_out_of_bounds, 140u,
                     "out-of-bounds subelement length");
    }
    {
        Builder builder(true);
        std::vector<std::uint8_t> bytes =
            add_header(builder, builder.uint8_matrix_for_test());
        const std::vector<std::uint8_t> pattern = {
            0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
            0x11, 0x22, 0x33, 0x00};
        const std::size_t base = find_offset(bytes, pattern);
        bytes[base + 11] = 0x7f;
        expect_error(bytes, {}, ErrorCode::noncanonical_alignment,
                     static_cast<std::uint64_t>(base + 11),
                     "non-zero alignment padding");
    }
    {
        Builder builder(true);
        std::vector<std::uint8_t> bytes =
            add_header(builder, builder.scalar_double("x", 1.0));
        bytes[130] = 5;
        bytes[131] = 0;
        expect_error(bytes, {}, ErrorCode::malformed_element, 130u,
                     "oversized compact tag");
    }
    {
        Builder builder(true);
        const auto bytes = add_header(
            builder,
            builder.matrix(
                MatrixClass::double_, {1, 1}, "bad",
                {builder.element(ElementType::double_,
                                 builder.double_data({1.0, 2.0}), false)}));
        expect_error(bytes, {}, ErrorCode::length_mismatch,
                     std::nullopt, "dense length mismatch");
    }
    {
        Builder builder(true);
        const auto bytes = add_header(
            builder,
            builder.sparse_matrix("bad_sparse", 2, 2, {0, 1}, {0, 2, 1},
                                  {1.0, 2.0}, {}));
        expect_error(bytes, {}, ErrorCode::invalid_sparse_index,
                     std::nullopt, "non-monotonic column pointers");
    }
    {
        Builder builder(true);
        const auto bytes =
            add_header(builder, builder.scalar_double("long_name", 1.0));
        ParserConfig config;
        config.max_metadata_bytes = 8;
        expect_error(bytes, config, ErrorCode::metadata_limit_exceeded,
                     std::nullopt, "metadata limit");
    }
    {
        Builder builder(true);
        const auto bytes = add_header(
            builder,
            builder.matrix(MatrixClass::cell, {1, 1}, "outer",
                           {builder.scalar_double("inner", 1.0)}));
        ParserConfig config;
        config.max_nesting = 1;
        expect_error(bytes, config, ErrorCode::nesting_too_deep,
                     std::nullopt, "nesting limit");
    }
    {
        Builder builder(true);
        const auto bytes =
            add_header(builder, builder.scalar_int32("tiny", 7));
        const std::size_t cut = bytes.size() - 6;
        ParseRun run;
        StreamParser parser(
            [&](const Event& event) {
                run.log.push_back(format_event(event));
                return true;
            },
            ParserConfig{});
        parser.feed(bytes.data(), cut);
        run.ok = parser.finish();
        run.error = parser.error();
        require(!run.ok, "truncated input unexpectedly parsed");
        require(run.error.has_value() &&
                    run.error->code == ErrorCode::truncated_input,
                "truncation was not reported");
        require(run.error->offset == cut,
                "truncation offset is not the first missing byte");
    }
}

void test_event_coverage() {
    ParserConfig config;
    config.numeric_chunk_bytes = 16;
    const auto bytes = full_fixture(true);
    std::uint64_t cell_events = 0;
    std::uint64_t struct_events = 0;
    std::vector<std::string> struct_names;
    bool saw_sparse_ir = false;
    bool saw_sparse_jc = false;
    StreamParser parser(
        [&](const Event& event) {
            if (event.kind == EventKind::cell_element) ++cell_events;
            if (event.kind == EventKind::struct_field) {
                ++struct_events;
                struct_names.push_back(
                    std::get<StructFieldEvent>(event.data).name);
            }
            if (event.kind == EventKind::sparse_index_chunk) {
                const auto& chunk =
                    std::get<SparseIndexChunkEvent>(event.data);
                saw_sparse_ir =
                    saw_sparse_ir ||
                    chunk.role == SparseIndexRole::row_indices;
                saw_sparse_jc =
                    saw_sparse_jc ||
                    chunk.role == SparseIndexRole::column_pointers;
            }
            return true;
        },
        config);
    parser.feed(bytes.data(), bytes.size());
    require(parser.finish(), "event coverage fixture failed");
    require(cell_events == 3, "expected three cell-element events");
    require(struct_events == 4, "expected four struct-field events");
    require((struct_names ==
             std::vector<std::string>{"alpha", "beta", "alpha", "beta"}),
            "struct field names are not cycling correctly");
    require(saw_sparse_ir && saw_sparse_jc,
            "sparse row/column index events were not both emitted");
}

}  // namespace

int main() {
    try {
        test_split_invariance();
        std::cout << "ok: arbitrary split invariance\n";
        test_values_and_big_endian();
        std::cout << "ok: endian decoding and values\n";
        test_event_coverage();
        std::cout << "ok: cell, struct and sparse events\n";
        test_errors();
        std::cout << "ok: precise error offsets\n";
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
