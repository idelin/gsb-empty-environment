#include "matstream/matstream.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

namespace matstream {
namespace {

constexpr std::uint32_t kSmallTagMaxData = 4;
constexpr std::uint32_t kFlagComplex = 0x0800u;
constexpr std::uint32_t kFlagGlobal = 0x0400u;
constexpr std::uint32_t kFlagLogical = 0x0200u;
constexpr std::size_t kHardMaxChunkBytes = 4u * 1024u * 1024u;

bool host_is_little_endian() noexcept {
    const std::uint16_t value = 1;
    return *reinterpret_cast<const std::uint8_t*>(&value) == 1;
}

std::uint32_t raw_u32(const std::uint8_t* p, bool little) noexcept {
    if (little) {
        return static_cast<std::uint32_t>(p[0]) |
               (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) |
               (static_cast<std::uint32_t>(p[3]) << 24);
    }
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

std::uint64_t align8(std::uint64_t value) noexcept {
    return (value + 7u) & ~std::uint64_t{7u};
}

bool add_would_overflow(std::uint64_t a, std::uint64_t b) noexcept {
    return b > std::numeric_limits<std::uint64_t>::max() - a;
}

std::size_t element_width(ElementType type) noexcept {
    switch (type) {
        case ElementType::int8:
        case ElementType::uint8:
        case ElementType::utf8:
            return 1;
        case ElementType::int16:
        case ElementType::uint16:
        case ElementType::utf16:
            return 2;
        case ElementType::int32:
        case ElementType::uint32:
        case ElementType::single:
        case ElementType::utf32:
            return 4;
        case ElementType::double_:
        case ElementType::int64:
        case ElementType::uint64:
            return 8;
        case ElementType::matrix:
        case ElementType::compressed:
            return 0;
    }
    return 0;
}

bool is_known_type(std::uint32_t value) noexcept {
    switch (value) {
        case 1: case 2: case 3: case 4: case 5: case 6: case 7:
        case 9: case 12: case 13: case 14: case 15: case 16:
        case 17: case 18:
            return true;
        default:
            return false;
    }
}

bool is_byte_name_type(ElementType type) noexcept {
    return type == ElementType::int8 || type == ElementType::uint8 ||
           type == ElementType::utf8;
}

bool is_index_type(ElementType type) noexcept {
    return element_width(type) != 0 && type != ElementType::single &&
           type != ElementType::double_;
}

bool is_dense_numeric_type(ElementType type) noexcept {
    switch (type) {
        case ElementType::int8:
        case ElementType::uint8:
        case ElementType::int16:
        case ElementType::uint16:
        case ElementType::int32:
        case ElementType::uint32:
        case ElementType::single:
        case ElementType::double_:
        case ElementType::int64:
        case ElementType::uint64:
            return true;
        case ElementType::matrix:
        case ElementType::compressed:
        case ElementType::utf8:
        case ElementType::utf16:
        case ElementType::utf32:
            return false;
    }
    return false;
}

MatrixClass matrix_class_from_flags(std::uint32_t flags) noexcept {
    return static_cast<MatrixClass>(flags & 0xffu);
}

bool matrix_class_is_known(MatrixClass cls) noexcept {
    switch (cls) {
        case MatrixClass::cell:
        case MatrixClass::struct_:
        case MatrixClass::object:
        case MatrixClass::char_:
        case MatrixClass::sparse:
        case MatrixClass::double_:
        case MatrixClass::single:
        case MatrixClass::int8:
        case MatrixClass::uint8:
        case MatrixClass::int16:
        case MatrixClass::uint16:
        case MatrixClass::int32:
        case MatrixClass::uint32:
        case MatrixClass::int64:
        case MatrixClass::uint64:
            return true;
    }
    return false;
}

ElementType dense_type_for_class(MatrixClass cls) noexcept {
    switch (cls) {
        case MatrixClass::double_: return ElementType::double_;
        case MatrixClass::single: return ElementType::single;
        case MatrixClass::int8: return ElementType::int8;
        case MatrixClass::uint8: return ElementType::uint8;
        case MatrixClass::int16: return ElementType::int16;
        case MatrixClass::uint16: return ElementType::uint16;
        case MatrixClass::int32: return ElementType::int32;
        case MatrixClass::uint32: return ElementType::uint32;
        case MatrixClass::int64: return ElementType::int64;
        case MatrixClass::uint64: return ElementType::uint64;
        case MatrixClass::char_: return ElementType::uint16;
        case MatrixClass::cell:
        case MatrixClass::struct_:
        case MatrixClass::object:
        case MatrixClass::sparse:
            break;
    }
    return ElementType::matrix;
}

std::uint64_t read_index_value(const std::uint8_t* data, std::size_t index,
                               ElementType type, bool little,
                               bool* negative) noexcept {
    *negative = false;
    switch (type) {
        case ElementType::int8: {
            std::int8_t v = 0;
            std::memcpy(&v, data + index, 1);
            if (v < 0) *negative = true;
            return static_cast<std::uint64_t>(v);
        }
        case ElementType::uint8:
            return data[index];
        case ElementType::int16: {
            std::uint16_t raw = 0;
            std::memcpy(&raw, data + index * 2, 2);
            if (!little) raw = static_cast<std::uint16_t>((raw >> 8) | (raw << 8));
            std::int16_t v = static_cast<std::int16_t>(raw);
            if (v < 0) *negative = true;
            return static_cast<std::uint64_t>(v);
        }
        case ElementType::uint16: {
            std::uint16_t raw = 0;
            std::memcpy(&raw, data + index * 2, 2);
            if (!little) raw = static_cast<std::uint16_t>((raw >> 8) | (raw << 8));
            return raw;
        }
        case ElementType::int32: {
            std::uint32_t raw = 0;
            std::memcpy(&raw, data + index * 4, 4);
            if (!little) {
                raw = (raw >> 24) | ((raw >> 8) & 0x0000ff00u) |
                      ((raw << 8) & 0x00ff0000u) | (raw << 24);
            }
            std::int32_t v = static_cast<std::int32_t>(raw);
            if (v < 0) *negative = true;
            return static_cast<std::uint64_t>(v);
        }
        case ElementType::uint32: {
            std::uint32_t raw = 0;
            std::memcpy(&raw, data + index * 4, 4);
            if (!little) {
                raw = (raw >> 24) | ((raw >> 8) & 0x0000ff00u) |
                      ((raw << 8) & 0x00ff0000u) | (raw << 24);
            }
            return raw;
        }
        case ElementType::int64: {
            std::uint64_t raw = 0;
            std::memcpy(&raw, data + index * 8, 8);
            if (!little) {
                raw = ((raw & 0x00000000000000ffull) << 56) |
                      ((raw & 0x000000000000ff00ull) << 40) |
                      ((raw & 0x0000000000ff0000ull) << 24) |
                      ((raw & 0x00000000ff000000ull) << 8) |
                      ((raw & 0x000000ff00000000ull) >> 8) |
                      ((raw & 0x0000ff0000000000ull) >> 24) |
                      ((raw & 0x00ff000000000000ull) >> 40) |
                      ((raw & 0xff00000000000000ull) >> 56);
            }
            std::int64_t v = static_cast<std::int64_t>(raw);
            if (v < 0) *negative = true;
            return static_cast<std::uint64_t>(v);
        }
        case ElementType::uint64: {
            std::uint64_t raw = 0;
            std::memcpy(&raw, data + index * 8, 8);
            if (!little) {
                raw = ((raw & 0x00000000000000ffull) << 56) |
                      ((raw & 0x000000000000ff00ull) << 40) |
                      ((raw & 0x0000000000ff0000ull) << 24) |
                      ((raw & 0x00000000ff000000ull) << 8) |
                      ((raw & 0x000000ff00000000ull) >> 8) |
                      ((raw & 0x0000ff0000000000ull) >> 24) |
                      ((raw & 0x00ff000000000000ull) >> 40) |
                      ((raw & 0xff00000000000000ull) >> 56);
            }
            return raw;
        }
        default:
            return 0;
    }
}

void swap_element_bytes(std::uint8_t* p, std::size_t width) noexcept {
    switch (width) {
        case 2:
            std::swap(p[0], p[1]);
            break;
        case 4:
            std::swap(p[0], p[3]);
            std::swap(p[1], p[2]);
            break;
        case 8:
            std::swap(p[0], p[7]);
            std::swap(p[1], p[6]);
            std::swap(p[2], p[5]);
            std::swap(p[3], p[4]);
            break;
        default:
            break;
    }
}

}  // namespace

std::string_view to_string(ElementType value) noexcept {
    switch (value) {
        case ElementType::int8: return "int8";
        case ElementType::uint8: return "uint8";
        case ElementType::int16: return "int16";
        case ElementType::uint16: return "uint16";
        case ElementType::int32: return "int32";
        case ElementType::uint32: return "uint32";
        case ElementType::single: return "single";
        case ElementType::double_: return "double";
        case ElementType::int64: return "int64";
        case ElementType::uint64: return "uint64";
        case ElementType::matrix: return "matrix";
        case ElementType::compressed: return "compressed";
        case ElementType::utf8: return "utf8";
        case ElementType::utf16: return "utf16";
        case ElementType::utf32: return "utf32";
    }
    return "unknown";
}

std::string_view to_string(MatrixClass value) noexcept {
    switch (value) {
        case MatrixClass::cell: return "cell";
        case MatrixClass::struct_: return "struct";
        case MatrixClass::object: return "object";
        case MatrixClass::char_: return "char";
        case MatrixClass::sparse: return "sparse";
        case MatrixClass::double_: return "double";
        case MatrixClass::single: return "single";
        case MatrixClass::int8: return "int8";
        case MatrixClass::uint8: return "uint8";
        case MatrixClass::int16: return "int16";
        case MatrixClass::uint16: return "uint16";
        case MatrixClass::int32: return "int32";
        case MatrixClass::uint32: return "uint32";
        case MatrixClass::int64: return "int64";
        case MatrixClass::uint64: return "uint64";
    }
    return "unknown";
}

std::string_view to_string(NumericRole value) noexcept {
    switch (value) {
        case NumericRole::matrix_real: return "matrix_real";
        case NumericRole::matrix_imag: return "matrix_imag";
        case NumericRole::char_data: return "char_data";
        case NumericRole::sparse_real: return "sparse_real";
        case NumericRole::sparse_imag: return "sparse_imag";
    }
    return "unknown";
}

std::string_view to_string(SparseIndexRole value) noexcept {
    switch (value) {
        case SparseIndexRole::row_indices: return "row_indices";
        case SparseIndexRole::column_pointers: return "column_pointers";
    }
    return "unknown";
}

std::string_view to_string(ErrorCode value) noexcept {
    switch (value) {
        case ErrorCode::invalid_version: return "invalid_version";
        case ErrorCode::invalid_endian_marker: return "invalid_endian_marker";
        case ErrorCode::invalid_element_type: return "invalid_element_type";
        case ErrorCode::unsupported_compressed_element: return "unsupported_compressed_element";
        case ErrorCode::malformed_element: return "malformed_element";
        case ErrorCode::element_out_of_bounds: return "element_out_of_bounds";
        case ErrorCode::noncanonical_alignment: return "noncanonical_alignment";
        case ErrorCode::nesting_too_deep: return "nesting_too_deep";
        case ErrorCode::metadata_limit_exceeded: return "metadata_limit_exceeded";
        case ErrorCode::invalid_array_flags: return "invalid_array_flags";
        case ErrorCode::invalid_matrix_structure: return "invalid_matrix_structure";
        case ErrorCode::length_mismatch: return "length_mismatch";
        case ErrorCode::invalid_dimension: return "invalid_dimension";
        case ErrorCode::invalid_sparse_index: return "invalid_sparse_index";
        case ErrorCode::truncated_input: return "truncated_input";
        case ErrorCode::internal_error: return "internal_error";
    }
    return "unknown";
}

struct StreamParser::Impl {
    enum class Stage : std::uint8_t {
        header,
        need_tag,
        element_data,
        element_pad,
        block_pad,
        done,
    };

    enum class Purpose : std::uint8_t {
        none,
        flags,
        dimensions,
        name,
        numeric_real,
        numeric_imag,
        char_data,
        sparse_ir,
        sparse_jc,
        sparse_real,
        sparse_imag,
        struct_field_length,
        struct_field_names,
        object_class_name,
    };

    enum class FramePhase : std::uint8_t {
        flags,
        dimensions,
        name,
        object_class_name,
        cell_data,
        struct_field_length,
        struct_field_names,
        struct_data,
        numeric_real,
        numeric_imag,
        sparse_ir,
        sparse_jc,
        sparse_real,
        sparse_imag,
        done,
    };

    struct Frame {
        std::uint64_t tag_offset = 0;
        std::uint64_t data_offset = 0;
        std::uint64_t end = 0;
        std::uint16_t depth = 0;
        MatrixClass cls = MatrixClass::double_;
        std::uint32_t flags = 0;
        std::uint32_t nzmax = 0;
        bool complex = false;
        bool logical = false;
        bool global = false;
        bool flags_seen = false;
        bool dimensions_seen = false;
        bool name_seen = false;
        std::vector<std::uint64_t> dimensions;
        std::uint64_t element_count = 0;
        FramePhase phase = FramePhase::flags;
        std::uint64_t child_index = 0;
        std::uint64_t field_name_length = 0;
        std::uint64_t field_count = 0;
        std::uint64_t struct_values_expected = 0;
        std::vector<std::uint8_t> field_table;
        bool field_table_ready = false;
        bool data_done = false;
        std::uint64_t jc_expected = 0;
        std::uint64_t last_jc = 0;
        std::uint64_t sparse_ir_count = 0;
        std::uint64_t sparse_nnz = 0;
        std::uint64_t sparse_data_count = 0;
    };

    struct ActiveElement {
        bool used = false;
        bool small_block = false;
        bool is_metadata = false;
        Purpose purpose = Purpose::none;
        ElementType type = ElementType::int8;
        std::uint64_t tag_offset = 0;
        std::uint64_t data_start = 0;
        std::uint64_t data_end = 0;
        std::uint64_t block_end = 0;
        std::uint64_t size = 0;
        std::uint64_t remaining = 0;
        std::size_t chunk_bytes = 0;
        std::size_t chunk_fill = 0;
        std::uint64_t emitted_bytes = 0;
        std::uint64_t emitted_elements = 0;
        std::vector<std::uint8_t> metadata_bytes;
    };

    Impl(EventCallback callback, ParserConfig config);

    EventCallback callback;
    ParserConfig config;
    bool host_little = true;
    bool file_little = true;
    Endianness file_endian = Endianness::little;

    Stage stage = Stage::header;
    std::array<std::uint8_t, kHeaderSize> header{};
    std::size_t header_length = 0;
    bool header_emitted = false;

    std::uint64_t position = 0;
    std::uint64_t received = 0;
    std::uint64_t ordinal = 0;
    bool failed_flag = false;
    bool stopped_flag = false;
    bool finished_flag = false;
    bool eof_requested = false;
    std::optional<ParseError> parse_error;

    const std::uint8_t* input = nullptr;
    std::size_t available = 0;

    std::array<std::uint8_t, 8> tag{};
    std::size_t tag_have = 0;
    std::uint32_t tag_stage = 0;
    std::uint64_t tag_start = 0;

    ActiveElement active;
    std::vector<std::uint8_t> chunk_stage;
    std::vector<Frame> frames;

    std::uint64_t pad_target = 0;
    bool pad_then_after_block = false;

    bool pump();
    bool process_header();
    bool process_need_tag();
    bool process_element_data();
    bool process_element_pad();
    bool process_block_pad();

    bool emit(EventKind kind, std::uint64_t offset, std::uint16_t depth,
              EventData data);
    bool fail(ErrorCode code, std::uint64_t offset, std::string message);

    bool create_small_element(ElementType type, std::uint64_t size);
    bool create_standard_element();
    bool create_element(ElementType type, std::uint64_t size,
                        std::uint64_t data_start, bool small);
    bool open_matrix(ElementType type, std::uint64_t size,
                     std::uint64_t data_start, bool top_level);
    bool begin_primitive(Purpose purpose, ElementType type, std::uint64_t size,
                         std::uint64_t data_start, std::uint64_t data_end,
                         bool small, std::uint64_t size_field_offset);

    bool validate_and_begin_parent_element(ElementType type, std::uint64_t size,
                                           std::uint64_t tag_offset,
                                           std::uint64_t data_start,
                                           std::uint64_t data_end,
                                           std::uint64_t size_field_offset);
    bool validate_dense_payload(ElementType type, std::uint64_t size,
                                std::uint64_t size_field_offset,
                                NumericRole role, Purpose& purpose);
    bool validate_sparse_index_payload(ElementType type, std::uint64_t size,
                                       std::uint64_t size_field_offset,
                                       SparseIndexRole role, Purpose& purpose);

    bool consume_metadata();
    bool finish_metadata();
    bool finish_flags();
    bool finish_dimensions();
    bool finish_name();
    bool finish_struct_field_length();
    bool finish_struct_field_names();
    bool finish_object_class_name();

    bool consume_stream();
    bool finish_stream();
    bool emit_stream_chunk(const std::uint8_t* data, std::size_t bytes);
    bool validate_index_chunk(const std::uint8_t* data, std::size_t bytes,
                              std::uint64_t source_offset);
    bool validate_buffer_values(const std::uint8_t* data, std::size_t bytes,
                                std::uint64_t source_offset);
    bool finish_active_element();
    bool after_block(std::uint64_t block_end);
    bool start_padding(std::uint64_t target, bool then_after_block);
    bool close_frame();
    bool frame_is_complete(const Frame& frame) const;
    bool append_metadata(const std::uint8_t* data, std::size_t count);
    std::size_t stored_metadata_bytes() const;
    bool decode_name(std::string& out) const;
    std::uint64_t size_field_offset(bool small, std::uint64_t tag_offset) const;
    std::uint16_t current_depth() const;
};

StreamParser::Impl::Impl(EventCallback cb, ParserConfig cfg)
    : callback(std::move(cb)), config(cfg) {
    host_little = host_is_little_endian();
    if (config.numeric_chunk_bytes == 0) {
        config.numeric_chunk_bytes = 64u * 1024u;
    }
    config.numeric_chunk_bytes =
        std::min(config.numeric_chunk_bytes, kHardMaxChunkBytes);
    if (config.max_nesting == 0) {
        config.max_nesting = 1;
    }
    if (config.max_dimensions == 0) {
        config.max_dimensions = 1;
    }
    if (config.max_metadata_bytes == 0) {
        config.max_metadata_bytes = 1;
    }
    chunk_stage.resize(std::max<std::size_t>(8, config.numeric_chunk_bytes));
}

bool StreamParser::Impl::emit(EventKind kind, std::uint64_t offset,
                              std::uint16_t depth, EventData data) {
    Event event;
    event.kind = kind;
    event.ordinal = ordinal++;
    event.offset = offset;
    event.depth = depth;
    event.data = std::move(data);
    if (callback && !callback(event)) {
        stopped_flag = true;
        return false;
    }
    return true;
}

bool StreamParser::Impl::fail(ErrorCode code, std::uint64_t offset,
                              std::string message) {
    if (failed_flag) {
        return false;
    }
    failed_flag = true;
    parse_error = ParseError{code, offset, message};
    ErrorEvent event_data;
    event_data.code = code;
    event_data.offset = offset;
    event_data.message = parse_error->message;
    emit(EventKind::error, offset, current_depth(),
         EventData(std::move(event_data)));
    return false;
}

std::uint16_t StreamParser::Impl::current_depth() const {
    if (frames.empty()) {
        return 0;
    }
    return frames.back().depth;
}

std::uint64_t StreamParser::Impl::size_field_offset(
    bool small, std::uint64_t offset) const {
    return offset + (small ? 2u : 4u);
}

bool StreamParser::Impl::pump() {
    while (!failed_flag && !stopped_flag && stage != Stage::done) {
        bool progressed = false;
        switch (stage) {
            case Stage::header:
                progressed = process_header();
                break;
            case Stage::need_tag:
                progressed = process_need_tag();
                break;
            case Stage::element_data:
                progressed = process_element_data();
                break;
            case Stage::element_pad:
                progressed = process_element_pad();
                break;
            case Stage::block_pad:
                progressed = process_block_pad();
                break;
            case Stage::done:
                break;
        }
        if (failed_flag || stopped_flag || !progressed) {
            break;
        }
    }
    return !failed_flag && !stopped_flag;
}

bool StreamParser::Impl::process_header() {
    bool progressed = false;
    while (header_length < kHeaderSize && available > 0) {
        std::size_t take = std::min<std::size_t>(
            available, kHeaderSize - header_length);
        std::memcpy(header.data() + header_length, input, take);
        header_length += take;
        input += take;
        available -= take;
        position += take;
        progressed = true;
    }

    if (header_length >= 125) {
        const std::uint8_t v0 = header[124];
        if (v0 != 0x00 && v0 != 0x01) {
            return fail(ErrorCode::invalid_version, 124,
                        "MAT-File version is not 0x0100");
        }
    }
    if (header_length >= 126) {
        const std::uint8_t v0 = header[124];
        const std::uint8_t v1 = header[125];
        if (v1 != static_cast<std::uint8_t>(1u - static_cast<unsigned>(v0))) {
            return fail(ErrorCode::invalid_version, 125,
                        "MAT-File version is not 0x0100");
        }
    }
    if (header_length < kHeaderSize) {
        return progressed;
    }

    const std::uint8_t b0 = header[126];
    const std::uint8_t b1 = header[127];
    const bool marker_im = b0 == 0x49 && b1 == 0x4d;
    const bool marker_mi = b0 == 0x4d && b1 == 0x49;
    if (!marker_im && !marker_mi) {
        const std::uint64_t bad_offset =
            (b0 != 0x49 && b0 != 0x4d) ? 126u : 127u;
        return fail(ErrorCode::invalid_endian_marker, bad_offset,
                    "MAT-File endian marker must be IM or MI");
    }

    file_little = marker_im;
    file_endian = marker_im ? Endianness::little : Endianness::big;
    const std::uint8_t expected0 = file_little ? 0x00 : 0x01;
    if (header[124] != expected0) {
        return fail(ErrorCode::invalid_version, 124,
                    "MAT-File version byte order contradicts endian marker");
    }

    FileHeaderEvent event_data;
    event_data.endianness = file_endian;
    event_data.version = 0x0100u;
    event_data.descriptive_text.assign(
        reinterpret_cast<const char*>(header.data()), 116);
    if (!emit(EventKind::file_header, 0, 0, EventData(std::move(event_data)))) {
        return false;
    }
    header_emitted = true;
    stage = Stage::need_tag;
    return true;
}

bool StreamParser::Impl::create_small_element(ElementType type,
                                              std::uint64_t size) {
    if (!is_known_type(static_cast<std::uint32_t>(type))) {
        return fail(ErrorCode::invalid_element_type, tag_start,
                    "unknown MAT data element type");
    }
    const std::uint64_t data_start = tag_start + 4;
    const std::uint64_t block_end = tag_start + 8;
    if (size > kSmallTagMaxData) {
        return fail(ErrorCode::malformed_element, tag_start + 2,
                    "small data element length exceeds four bytes");
    }
    if (!frames.empty() && block_end > frames.back().end) {
        return fail(ErrorCode::element_out_of_bounds,
                    size_field_offset(true, tag_start),
                    "small data element crosses its parent boundary");
    }
    return create_element(type, size, data_start, true);
}

bool StreamParser::Impl::create_standard_element() {
    const ElementType type =
        static_cast<ElementType>(raw_u32(tag.data(), file_little));
    const std::uint64_t size =
        raw_u32(tag.data() + 4, file_little);
    if (!is_known_type(static_cast<std::uint32_t>(type))) {
        return fail(ErrorCode::invalid_element_type, tag_start,
                    "unknown MAT data element type");
    }
    const std::uint64_t data_start = tag_start + 8;
    if (add_would_overflow(data_start, size)) {
        return fail(ErrorCode::element_out_of_bounds, tag_start + 4,
                    "data element length overflows the stream offset space");
    }
    const std::uint64_t data_end = data_start + size;
    if (!frames.empty() && data_end > frames.back().end) {
        return fail(ErrorCode::element_out_of_bounds, tag_start + 4,
                    "subelement length crosses its parent boundary");
    }
    return create_element(type, size, data_start, false);
}

bool StreamParser::Impl::create_element(
    ElementType type, std::uint64_t size, std::uint64_t data_start,
    bool small) {
    if (type == ElementType::compressed) {
        return fail(ErrorCode::unsupported_compressed_element, tag_start,
                    "compressed MAT elements are not supported by this stream parser");
    }
    if (small && type == ElementType::matrix) {
        return fail(ErrorCode::invalid_matrix_structure, tag_start,
                    "miMATRIX cannot use a compact inline tag");
    }

    if (frames.empty()) {
        if (type != ElementType::matrix) {
            return fail(ErrorCode::invalid_element_type, tag_start,
                        "top-level MAT stream element is not miMATRIX");
        }
        return open_matrix(type, size, data_start, true);
    }

    return validate_and_begin_parent_element(
        type, size, tag_start, data_start, data_start + size,
        size_field_offset(small, tag_start));
}

bool StreamParser::Impl::begin_primitive(
    Purpose purpose, ElementType type, std::uint64_t size,
    std::uint64_t data_start, std::uint64_t data_end, bool small,
    std::uint64_t size_field_offset_value) {
    const std::size_t width = element_width(type);
    if (purpose == Purpose::numeric_real || purpose == Purpose::numeric_imag ||
        purpose == Purpose::char_data || purpose == Purpose::sparse_ir ||
        purpose == Purpose::sparse_jc || purpose == Purpose::sparse_real ||
        purpose == Purpose::sparse_imag) {
        if (width == 0 || size % width != 0) {
            return fail(ErrorCode::length_mismatch, size_field_offset_value,
                        "numeric element byte length is not a multiple of its type width");
        }
    }

    active = ActiveElement{};
    active.used = true;
    active.small_block = small;
    active.purpose = purpose;
    active.type = type;
    active.tag_offset = tag_start;
    active.data_start = data_start;
    active.data_end = data_end;
    active.block_end = small ? tag_start + 8 : data_end;
    active.size = size;
    active.remaining = size;

    const bool streamed =
        purpose == Purpose::numeric_real || purpose == Purpose::numeric_imag ||
        purpose == Purpose::char_data || purpose == Purpose::sparse_ir ||
        purpose == Purpose::sparse_jc || purpose == Purpose::sparse_real ||
        purpose == Purpose::sparse_imag;
    active.is_metadata = !streamed;

    if (streamed && width != 0) {
        const std::size_t width_chunks =
            std::max<std::size_t>(1, config.numeric_chunk_bytes / width);
        active.chunk_bytes = width_chunks * width;
    }
    if (active.is_metadata) {
        const std::size_t already_stored = stored_metadata_bytes();
        if (size > config.max_metadata_bytes ||
            already_stored > config.max_metadata_bytes ||
            size > config.max_metadata_bytes - already_stored) {
            return fail(ErrorCode::metadata_limit_exceeded,
                        size_field_offset_value,
                        "metadata workspace would exceed the configured limit");
        }
        active.metadata_bytes.reserve(static_cast<std::size_t>(
            size));
    }
    stage = Stage::element_data;
    return true;
}

bool StreamParser::Impl::process_need_tag() {
    while (true) {
        if (tag_have == 0 && !frames.empty() && position == frames.back().end) {
            if (!frame_is_complete(frames.back())) {
                return fail(ErrorCode::invalid_matrix_structure, position,
                            "matrix payload ended before all required subelements arrived");
            }
            return close_frame();
        }
        if (!frames.empty() && position > frames.back().end) {
            return fail(ErrorCode::internal_error, position,
                        "parser position moved beyond the current matrix boundary");
        }
        if (!frames.empty() && frames.back().end - position < 8 && tag_have == 0) {
            return fail(ErrorCode::invalid_matrix_structure, position,
                        "remaining matrix payload is too short to hold another tag");
        }
        if (available == 0) {
            return false;
        }

        if (tag_have == 0) {
            if ((position & 7u) != 0) {
                return fail(ErrorCode::noncanonical_alignment, position,
                            "MAT data element tag is not 8-byte aligned");
            }
            tag_start = position;
            tag_stage = 0;
        }

        if (tag_have < 4) {
            const std::size_t take = std::min<std::size_t>(4 - tag_have, available);
            std::memcpy(tag.data() + tag_have, input, take);
            tag_have += take;
            input += take;
            available -= take;
            position += take;
            if (tag_have < 4) {
                return true;
            }
        }

        if (tag_stage == 0) {
            const std::uint32_t word = raw_u32(tag.data(), file_little);
            if ((word >> 16) != 0) {
                const std::uint32_t small_type =
                    file_little ? (word & 0xffffu) : (word >> 16);
                const std::uint32_t small_size =
                    file_little ? (word >> 16) : (word & 0xffffu);
                tag_have = 0;
                tag_stage = 0;
                return create_small_element(
                    static_cast<ElementType>(small_type), small_size);
            }
            tag_stage = 1;
        }

        if (tag_stage == 1) {
            if (tag_have < 8) {
                const std::size_t take = std::min<std::size_t>(8 - tag_have, available);
                std::memcpy(tag.data() + tag_have, input, take);
                tag_have += take;
                input += take;
                available -= take;
                position += take;
                if (tag_have < 8) {
                    return true;
                }
            }
            tag_have = 0;
            tag_stage = 0;
            return create_standard_element();
        }
    }
}

bool StreamParser::Impl::validate_and_begin_parent_element(
    ElementType type, std::uint64_t size, std::uint64_t tag_offset_value,
    std::uint64_t data_start, std::uint64_t data_end,
    std::uint64_t size_field_offset_value) {
    Frame& frame = frames.back();
    const std::uint64_t tag_offset = tag_offset_value;
    const bool is_matrix_type = type == ElementType::matrix;

    auto begin_metadata = [&](Purpose purpose) -> bool {
        const bool small = (tag_offset + 4 == data_start);
        return begin_primitive(purpose, type, size, data_start, data_end,
                               small, size_field_offset_value);
    };

    auto require_matrix = [&](bool cell_context) -> bool {
        if (!is_matrix_type) {
            return fail(ErrorCode::invalid_matrix_structure, tag_offset,
                        cell_context
                            ? "cell payload contains a non-matrix element"
                            : "struct payload contains a non-matrix field value");
        }
        if (frames.size() + 1 > config.max_nesting) {
            return fail(ErrorCode::nesting_too_deep, tag_offset,
                        "MAT nesting depth exceeds the configured limit");
        }

        if (cell_context) {
            if (frame.child_index >= frame.element_count) {
                return fail(ErrorCode::length_mismatch, size_field_offset_value,
                            "cell payload contains more matrices than its dimensions allow");
            }
            CellElementEvent event_data;
            event_data.index = frame.child_index;
            event_data.cell_count = frame.element_count;
            if (!emit(EventKind::cell_element, tag_offset, frame.depth,
                      EventData(std::move(event_data)))) {
                return false;
            }
            ++frame.child_index;
        } else {
            if (frame.child_index >= frame.struct_values_expected) {
                return fail(ErrorCode::length_mismatch, size_field_offset_value,
                            "struct payload contains more field values than expected");
            }
            if (frame.field_count == 0 ||
                frame.field_name_length == 0) {
                return fail(ErrorCode::invalid_matrix_structure, tag_offset,
                            "struct field value has no corresponding field name");
            }
            const std::uint64_t field_index =
                frame.child_index % frame.field_count;
            const std::uint64_t struct_index =
                frame.child_index / frame.field_count;
            const std::uint64_t name_start =
                field_index * frame.field_name_length;
            if (name_start >= frame.field_table.size()) {
                return fail(ErrorCode::internal_error, tag_offset,
                            "struct field name index is outside the field table");
            }
            std::size_t name_length = 0;
            const std::size_t max_length = static_cast<std::size_t>(
                std::min<std::uint64_t>(
                    frame.field_name_length,
                    frame.field_table.size() - name_start));
            while (name_length < max_length &&
                   frame.field_table[static_cast<std::size_t>(name_start) +
                                     name_length] != 0) {
                ++name_length;
            }
            StructFieldEvent event_data;
            event_data.value_index = frame.child_index;
            event_data.struct_element_index = struct_index;
            event_data.field_index = field_index;
            event_data.name.assign(
                reinterpret_cast<const char*>(
                    frame.field_table.data() + name_start),
                name_length);
            if (!emit(EventKind::struct_field, tag_offset, frame.depth,
                      EventData(std::move(event_data)))) {
                return false;
            }
            ++frame.child_index;
        }
        return open_matrix(type, size, data_start, false);
    };

    switch (frame.phase) {
        case FramePhase::flags:
            if (type != ElementType::uint32) {
                return fail(ErrorCode::invalid_element_type, tag_offset,
                            "array flags element must use miUINT32");
            }
            if (size != 8) {
                return fail(ErrorCode::malformed_element,
                            size_field_offset_value,
                            "array flags payload must contain exactly 8 bytes");
            }
            return begin_metadata(Purpose::flags);

        case FramePhase::dimensions:
            if (type != ElementType::int32) {
                return fail(ErrorCode::invalid_element_type, tag_offset,
                            "dimensions element must use miINT32");
            }
            if (size < 4 || size % 4 != 0) {
                return fail(ErrorCode::malformed_element, size_field_offset_value,
                            "dimensions must be a non-empty multiple-of-four-byte miINT32 element");
            }
            if (size / 4 > config.max_dimensions ||
                size > config.max_metadata_bytes) {
                return fail(ErrorCode::metadata_limit_exceeded,
                            size_field_offset_value,
                            "dimension count exceeds the configured metadata limit");
            }
            return begin_metadata(Purpose::dimensions);

        case FramePhase::name:
            if (!is_byte_name_type(type)) {
                return fail(ErrorCode::invalid_element_type, tag_offset,
                            "array name must use a byte-sized character element");
            }
            if (size > config.max_metadata_bytes) {
                return fail(ErrorCode::metadata_limit_exceeded,
                            size_field_offset_value,
                            "array name exceeds the configured metadata limit");
            }
            return begin_metadata(Purpose::name);

        case FramePhase::object_class_name:
            if (!is_byte_name_type(type)) {
                return fail(ErrorCode::invalid_element_type, tag_offset,
                            "object class name must use a byte-sized character element");
            }
            if (size > config.max_metadata_bytes) {
                return fail(ErrorCode::metadata_limit_exceeded,
                            size_field_offset_value,
                            "object class name exceeds the configured metadata limit");
            }
            return begin_metadata(Purpose::object_class_name);

        case FramePhase::cell_data:
            return require_matrix(true);

        case FramePhase::struct_field_length:
            if (type != ElementType::int32) {
                return fail(ErrorCode::invalid_element_type, tag_offset,
                            "struct field-name length element must use miINT32");
            }
            if (size != 4) {
                return fail(ErrorCode::malformed_element,
                            size_field_offset_value,
                            "struct field-name length payload must be 4 bytes");
            }
            return begin_metadata(Purpose::struct_field_length);

        case FramePhase::struct_field_names:
            if (!is_byte_name_type(type)) {
                return fail(ErrorCode::invalid_element_type, tag_offset,
                            "struct field-name table must use a byte-sized character element");
            }
            if (size > config.max_metadata_bytes) {
                return fail(ErrorCode::metadata_limit_exceeded,
                            size_field_offset_value,
                            "struct field-name table exceeds the configured metadata limit");
            }
            return begin_metadata(Purpose::struct_field_names);

        case FramePhase::struct_data:
            return require_matrix(false);

        case FramePhase::numeric_real: {
            const NumericRole role = frame.cls == MatrixClass::char_
                                         ? NumericRole::char_data
                                         : NumericRole::matrix_real;
            Purpose purpose = Purpose::none;
            if (!validate_dense_payload(type, size, size_field_offset_value,
                                        role, purpose)) {
                return false;
            }
            return begin_metadata(purpose);
        }

        case FramePhase::numeric_imag: {
            Purpose purpose = Purpose::none;
            if (!validate_dense_payload(type, size, size_field_offset_value,
                                        NumericRole::matrix_imag, purpose)) {
                return false;
            }
            return begin_metadata(purpose);
        }

        case FramePhase::sparse_ir:
        case FramePhase::sparse_jc: {
            const SparseIndexRole role =
                frame.phase == FramePhase::sparse_ir
                    ? SparseIndexRole::row_indices
                    : SparseIndexRole::column_pointers;
            Purpose purpose = Purpose::none;
            if (!validate_sparse_index_payload(type, size,
                                               size_field_offset_value,
                                               role, purpose)) {
                return false;
            }
            return begin_metadata(purpose);
        }

        case FramePhase::sparse_real:
        case FramePhase::sparse_imag: {
            if (!is_dense_numeric_type(type)) {
                return fail(ErrorCode::invalid_element_type, tag_offset,
                            "sparse numeric payload must use a numeric element type");
            }
            const std::size_t width = element_width(type);
            if (width == 0 || size % width != 0) {
                return fail(ErrorCode::length_mismatch, size_field_offset_value,
                            "sparse numeric payload is not a whole number of typed elements");
            }
            const std::uint64_t count = size / width;
            const std::uint64_t expected_count =
                frame.phase == FramePhase::sparse_real
                    ? frame.sparse_nnz
                    : frame.sparse_data_count;
            if (count != expected_count) {
                return fail(ErrorCode::length_mismatch, size_field_offset_value,
                            "sparse numeric payload length does not match its column pointers");
            }
            const Purpose purpose =
                frame.phase == FramePhase::sparse_real
                    ? Purpose::sparse_real
                    : Purpose::sparse_imag;
            return begin_metadata(purpose);
        }

        case FramePhase::done:
            return fail(ErrorCode::invalid_matrix_structure, tag_offset,
                        "matrix payload has trailing subelements after its declared data");
    }
    return fail(ErrorCode::internal_error, tag_offset,
                "unreachable matrix phase");
}

bool StreamParser::Impl::validate_dense_payload(
    ElementType type, std::uint64_t size, std::uint64_t size_field_offset_value,
    NumericRole role, Purpose& purpose) {
    const Frame& frame = frames.back();
    const ElementType expected = dense_type_for_class(frame.cls);
    const bool is_char = frame.cls == MatrixClass::char_;

    bool type_ok = type == expected;
    if (is_char && (type == ElementType::uint8 || type == ElementType::int8 ||
                    type == ElementType::utf8 || type == ElementType::utf16 ||
                    type == ElementType::utf32)) {
        type_ok = true;
    }
    if (!type_ok) {
        return fail(ErrorCode::invalid_element_type, tag_start,
                    role == NumericRole::matrix_imag
                        ? "matrix imaginary payload type does not match the matrix class"
                        : "matrix numeric payload type does not match the matrix class");
    }

    const std::size_t width = element_width(type);
    if (width == 0 || size % width != 0) {
        return fail(ErrorCode::length_mismatch, size_field_offset_value,
                    "matrix numeric payload is not a whole number of typed elements");
    }
    const std::uint64_t count = size / width;
    if (count != frame.element_count) {
        return fail(ErrorCode::length_mismatch, size_field_offset_value,
                    "matrix numeric payload length does not match its dimensions");
    }

    if (role == NumericRole::char_data) {
        purpose = Purpose::char_data;
    } else if (role == NumericRole::matrix_imag) {
        purpose = Purpose::numeric_imag;
    } else {
        purpose = Purpose::numeric_real;
    }
    return true;
}

bool StreamParser::Impl::validate_sparse_index_payload(
    ElementType type, std::uint64_t size, std::uint64_t size_field_offset_value,
    SparseIndexRole role, Purpose& purpose) {
    const Frame& frame = frames.back();
    if (!is_index_type(type)) {
        return fail(ErrorCode::invalid_element_type, tag_start,
                    "sparse index payload must use an integer element type");
    }
    const std::size_t width = element_width(type);
    if (width == 0 || size % width != 0) {
        return fail(ErrorCode::length_mismatch, size_field_offset_value,
                    "sparse index payload is not a whole number of typed elements");
    }
    const std::uint64_t count = size / width;
    if (role == SparseIndexRole::row_indices) {
        if (count > frame.nzmax) {
            return fail(ErrorCode::length_mismatch, size_field_offset_value,
                        "sparse row-index count exceeds nzmax");
        }
        purpose = Purpose::sparse_ir;
        return true;
    }

    if (frame.dimensions.size() != 2) {
        return fail(ErrorCode::invalid_matrix_structure, tag_start,
                    "compressed sparse matrices must have exactly two dimensions");
    }
    const std::uint64_t columns = frame.dimensions[1];
    if (columns == std::numeric_limits<std::uint64_t>::max()) {
        return fail(ErrorCode::invalid_dimension, tag_start,
                    "sparse column count is too large");
    }
    if (count != columns + 1) {
        return fail(ErrorCode::length_mismatch, size_field_offset_value,
                    "sparse column-pointer count must equal columns + 1");
    }
    purpose = Purpose::sparse_jc;
    return true;
}

bool StreamParser::Impl::open_matrix(
    ElementType type, std::uint64_t size, std::uint64_t data_start,
    bool top_level) {
    if (type != ElementType::matrix) {
        return fail(ErrorCode::internal_error, tag_start,
                    "open_matrix called for a non-matrix type");
    }
    if (frames.size() + 1 > config.max_nesting) {
        return fail(ErrorCode::nesting_too_deep, tag_start,
                    "MAT nesting depth exceeds the configured limit");
    }
    if (add_would_overflow(data_start, size)) {
        return fail(ErrorCode::element_out_of_bounds, tag_start + 4,
                    "matrix payload length overflows the stream offset space");
    }

    MatrixBeginEvent event_data;
    event_data.tag_offset = tag_start;
    event_data.data_offset = data_start;
    event_data.payload_size = size;
    event_data.depth = static_cast<std::uint16_t>(frames.size() + 1);
    event_data.top_level = top_level;
    if (!emit(EventKind::matrix_begin, tag_start, event_data.depth,
              EventData(std::move(event_data)))) {
        return false;
    }

    Frame frame;
    frame.tag_offset = tag_start;
    frame.data_offset = data_start;
    frame.end = data_start + size;
    frame.depth = static_cast<std::uint16_t>(frames.size() + 1);
    frame.phase = FramePhase::flags;
    frames.push_back(std::move(frame));
    stage = Stage::need_tag;
    return true;
}

bool StreamParser::Impl::process_element_data() {
    if (!active.used) {
        return fail(ErrorCode::internal_error, position,
                    "element data state entered without an active element");
    }
    if (active.remaining == 0) {
        return finish_active_element();
    }
    if (active.is_metadata) {
        return consume_metadata();
    }
    return consume_stream();
}

bool StreamParser::Impl::append_metadata(const std::uint8_t* data,
                                         std::size_t count) {
    const std::size_t stored = stored_metadata_bytes();
    if (stored > config.max_metadata_bytes ||
        count > config.max_metadata_bytes - stored) {
        return fail(ErrorCode::metadata_limit_exceeded, position,
                    "metadata workspace would exceed the configured limit");
    }
    active.metadata_bytes.insert(
        active.metadata_bytes.end(), data, data + count);
    return true;
}

std::size_t StreamParser::Impl::stored_metadata_bytes() const {
    std::size_t total = active.metadata_bytes.size();
    for (const Frame& frame : frames) {
        if (total > config.max_metadata_bytes ||
            frame.field_table.size() >
                config.max_metadata_bytes - total) {
            return config.max_metadata_bytes + 1;
        }
        total += frame.field_table.size();
    }
    return total;
}

bool StreamParser::Impl::consume_metadata() {
    bool progressed = false;
    while (active.remaining > 0 && available > 0) {
        const std::size_t take = static_cast<std::size_t>(
            std::min<std::uint64_t>(active.remaining, available));
        if (!append_metadata(input, take)) {
            return false;
        }
        input += take;
        available -= take;
        position += take;
        active.remaining -= take;
        progressed = true;
    }
    if (active.remaining == 0) {
        return finish_active_element();
    }
    return progressed;
}

bool StreamParser::Impl::finish_active_element() {
    if (!active.used) {
        return fail(ErrorCode::internal_error, position,
                    "no active element to finish");
    }

    if (active.is_metadata) {
        if (!finish_metadata()) {
            return false;
        }
    } else {
        if (!finish_stream()) {
            return false;
        }
    }

    const bool small = active.small_block;
    const std::uint64_t data_end = active.data_end;
    const std::uint64_t block_end = active.block_end;
    active.used = false;

    if (small) {
        if (block_end < position) {
            return fail(ErrorCode::internal_error, position,
                        "compact tag block ended before its data");
        }
        if (block_end == position) {
            return after_block(block_end);
        }
        return start_padding(block_end, true);
    }
    return after_block(data_end);
}

bool StreamParser::Impl::finish_flags() {
    Frame& frame = frames.back();
    if (active.metadata_bytes.size() != 8) {
        return fail(ErrorCode::malformed_element, active.data_start,
                    "array flags payload does not contain two 32-bit words");
    }
    const std::uint32_t flags =
        raw_u32(active.metadata_bytes.data(), file_little);
    const std::uint32_t nzmax =
        raw_u32(active.metadata_bytes.data() + 4, file_little);
    const MatrixClass cls = matrix_class_from_flags(flags);
    if (!matrix_class_is_known(cls)) {
        return fail(ErrorCode::invalid_array_flags, active.data_start,
                    "array flags contain an unknown MATLAB matrix class");
    }

    frame.flags = flags;
    frame.nzmax = nzmax;
    frame.cls = cls;
    frame.complex = (flags & kFlagComplex) != 0;
    frame.logical = (flags & kFlagLogical) != 0;
    frame.global = (flags & kFlagGlobal) != 0;
    frame.flags_seen = true;
    frame.phase = FramePhase::dimensions;

    ArrayFlagsEvent event_data;
    event_data.flags = flags;
    event_data.matrix_class = cls;
    event_data.complex = frame.complex;
    event_data.logical = frame.logical;
    event_data.global = frame.global;
    event_data.nzmax = nzmax;
    return emit(EventKind::array_flags, active.tag_offset, frame.depth,
                EventData(std::move(event_data)));
}

bool StreamParser::Impl::finish_dimensions() {
    Frame& frame = frames.back();
    const std::size_t bytes = active.metadata_bytes.size();
    if (bytes < 4 || bytes % 4 != 0) {
        return fail(ErrorCode::malformed_element, active.data_start,
                    "dimension payload must contain one or more miINT32 values");
    }
    const std::size_t count = bytes / 4;
    if (count > config.max_dimensions) {
        return fail(ErrorCode::metadata_limit_exceeded, active.tag_offset,
                    "dimension count exceeds the configured limit");
    }

    std::vector<std::uint64_t> dimensions;
    dimensions.reserve(count);
    std::uint64_t elements = 1;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t raw =
            raw_u32(active.metadata_bytes.data() + i * 4, file_little);
        const std::int32_t signed_value = static_cast<std::int32_t>(raw);
        if (signed_value < 0) {
            return fail(ErrorCode::invalid_dimension,
                        active.data_start + i * 4,
                        "matrix dimension is negative");
        }
        const std::uint64_t value =
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(signed_value));
        if (value != 0) {
            if (elements == 0) {
                elements = 0;
            } else if (elements >
                       std::numeric_limits<std::uint64_t>::max() / value) {
                return fail(ErrorCode::invalid_dimension,
                            active.data_start + i * 4,
                            "matrix element count overflows 64 bits");
            } else {
                elements *= value;
            }
        } else {
            elements = 0;
        }
        dimensions.push_back(value);
    }

    if (frame.cls == MatrixClass::sparse && dimensions.size() != 2) {
        const std::uint64_t bad_offset =
            dimensions.size() > 2
                ? active.data_start + 2 * 4
                : active.data_start;
        return fail(ErrorCode::invalid_dimension, bad_offset,
                    "compressed sparse matrices must have exactly two dimensions");
    }

    frame.dimensions = dimensions;
    frame.element_count = elements;
    frame.dimensions_seen = true;
    frame.phase = FramePhase::name;

    DimensionsEvent event_data;
    event_data.dimensions = std::move(dimensions);
    event_data.element_count = elements;
    if (!emit(EventKind::dimensions, active.tag_offset, frame.depth,
              EventData(std::move(event_data)))) {
        return false;
    }
    return true;
}

bool StreamParser::Impl::decode_name(std::string& out) const {
    if (active.type != ElementType::int8 && active.type != ElementType::uint8 &&
        active.type != ElementType::utf8) {
        return false;
    }
    out.assign(reinterpret_cast<const char*>(active.metadata_bytes.data()),
               active.metadata_bytes.size());
    while (!out.empty() && out.back() == '\0') {
        out.pop_back();
    }
    return true;
}

bool StreamParser::Impl::finish_name() {
    Frame& frame = frames.back();
    std::string name;
    if (!decode_name(name)) {
        return fail(ErrorCode::internal_error, active.tag_offset,
                    "byte-sized name could not be decoded");
    }
    frame.name_seen = true;
    ArrayNameEvent event_data;
    event_data.name = std::move(name);
    if (!emit(EventKind::array_name, active.tag_offset, frame.depth,
              EventData(std::move(event_data)))) {
        return false;
    }

    switch (frame.cls) {
        case MatrixClass::cell:
            frame.phase = FramePhase::cell_data;
            break;
        case MatrixClass::struct_:
            frame.phase = FramePhase::struct_field_length;
            break;
        case MatrixClass::object:
            frame.phase = FramePhase::object_class_name;
            break;
        case MatrixClass::sparse:
            frame.phase = FramePhase::sparse_ir;
            frame.jc_expected =
                frame.dimensions.size() > 1 ? frame.dimensions[1] + 1 : 0;
            break;
        case MatrixClass::char_:
        case MatrixClass::double_:
        case MatrixClass::single:
        case MatrixClass::int8:
        case MatrixClass::uint8:
        case MatrixClass::int16:
        case MatrixClass::uint16:
        case MatrixClass::int32:
        case MatrixClass::uint32:
        case MatrixClass::int64:
        case MatrixClass::uint64:
            frame.phase = FramePhase::numeric_real;
            break;
    }
    return true;
}

bool StreamParser::Impl::finish_struct_field_length() {
    Frame& frame = frames.back();
    if (active.metadata_bytes.size() != 4) {
        return fail(ErrorCode::malformed_element, active.data_start,
                    "struct field-name length payload must be four bytes");
    }
    const std::uint32_t raw =
        raw_u32(active.metadata_bytes.data(), file_little);
    frame.field_name_length = raw;
    if (frame.field_name_length > config.max_metadata_bytes) {
        return fail(ErrorCode::metadata_limit_exceeded, active.data_start,
                    "struct field-name length exceeds the metadata limit");
    }
    frame.phase = FramePhase::struct_field_names;
    return true;
}

bool StreamParser::Impl::finish_struct_field_names() {
    Frame& frame = frames.back();
    const std::uint64_t size = active.metadata_bytes.size();
    if (frame.field_name_length == 0) {
        if (size != 0) {
            return fail(ErrorCode::malformed_element, active.tag_offset,
                        "non-empty struct field-name table has zero name length");
        }
        frame.field_count = 0;
    } else {
        if (size % frame.field_name_length != 0) {
            const std::uint64_t size_offset =
                size_field_offset(active.small_block, active.tag_offset);
            return fail(ErrorCode::length_mismatch, size_offset,
                        "struct field-name table length is not a multiple of field length");
        }
        frame.field_count = size / frame.field_name_length;
    }

    if (frame.field_count != 0 &&
        frame.element_count >
            std::numeric_limits<std::uint64_t>::max() /
                frame.field_count) {
        return fail(ErrorCode::length_mismatch, active.tag_offset,
                    "struct field-value count overflows 64 bits");
    }
    frame.struct_values_expected = frame.element_count * frame.field_count;
    frame.field_table = std::move(active.metadata_bytes);
    frame.field_table_ready = true;
    frame.phase =
        frame.struct_values_expected == 0 ? FramePhase::done
                                         : FramePhase::struct_data;

    StructFieldTableEvent event_data;
    event_data.field_name_length =
        static_cast<std::uint32_t>(frame.field_name_length);
    event_data.field_count = frame.field_count;
    event_data.struct_element_count = frame.element_count;
    event_data.names = frame.field_table.data();
    event_data.names_size = frame.field_table.size();
    return emit(EventKind::struct_field_table, active.tag_offset, frame.depth,
                EventData(std::move(event_data)));
}

bool StreamParser::Impl::finish_object_class_name() {
    Frame& frame = frames.back();
    std::string class_name;
    if (!decode_name(class_name)) {
        return fail(ErrorCode::internal_error, active.tag_offset,
                    "object class name could not be decoded");
    }
    frame.phase = FramePhase::struct_field_length;
    return true;
}

bool StreamParser::Impl::finish_metadata() {
    switch (active.purpose) {
        case Purpose::flags:
            return finish_flags();
        case Purpose::dimensions:
            return finish_dimensions();
        case Purpose::name:
            return finish_name();
        case Purpose::struct_field_length:
            return finish_struct_field_length();
        case Purpose::struct_field_names:
            return finish_struct_field_names();
        case Purpose::object_class_name:
            return finish_object_class_name();
        case Purpose::none:
        case Purpose::numeric_real:
        case Purpose::numeric_imag:
        case Purpose::char_data:
        case Purpose::sparse_ir:
        case Purpose::sparse_jc:
        case Purpose::sparse_real:
        case Purpose::sparse_imag:
            break;
    }
    return fail(ErrorCode::internal_error, active.tag_offset,
                "metadata element reached the numeric completion path");
}

bool StreamParser::Impl::validate_index_chunk(
    const std::uint8_t* data, std::size_t bytes, std::uint64_t source_offset) {
    Frame& frame = frames.back();
    const std::size_t width = element_width(active.type);
    if (width == 0) {
        return fail(ErrorCode::internal_error, source_offset,
                    "zero-width sparse index type");
    }
    const std::size_t count = bytes / width;
    for (std::size_t i = 0; i < count; ++i) {
        bool negative = false;
        const std::uint64_t value =
            read_index_value(data, i, active.type, file_little, &negative);
        const std::uint64_t value_offset =
            source_offset + static_cast<std::uint64_t>(i) * width;
        if (negative) {
            return fail(ErrorCode::invalid_sparse_index, value_offset,
                        "sparse index is negative");
        }

        if (active.purpose == Purpose::sparse_ir) {
            const std::uint64_t rows =
                frame.dimensions.empty() ? 0 : frame.dimensions[0];
            if (rows == 0 || value >= rows) {
                return fail(ErrorCode::invalid_sparse_index, value_offset,
                            "sparse row index is outside the matrix row range");
            }
        } else if (active.purpose == Purpose::sparse_jc) {
            if (active.emitted_elements == 0 && i == 0 && value != 0) {
                return fail(ErrorCode::invalid_sparse_index, value_offset,
                            "first sparse column pointer is not zero");
            }
            if (value < frame.last_jc) {
                return fail(ErrorCode::invalid_sparse_index, value_offset,
                            "sparse column pointers are not monotonically increasing");
            }
            if (value > frame.nzmax) {
                return fail(ErrorCode::invalid_sparse_index, value_offset,
                            "sparse column pointer exceeds nzmax");
            }
            frame.last_jc = value;
        }
    }
    return true;
}

bool StreamParser::Impl::validate_buffer_values(
    const std::uint8_t* data, std::size_t bytes, std::uint64_t source_offset) {
    if (active.purpose == Purpose::sparse_ir ||
        active.purpose == Purpose::sparse_jc) {
        return validate_index_chunk(data, bytes, source_offset);
    }
    return true;
}

bool StreamParser::Impl::emit_stream_chunk(const std::uint8_t* data,
                                          std::size_t bytes) {
    if (bytes == 0) {
        return true;
    }
    const std::size_t width = element_width(active.type);
    if (width == 0 || bytes % width != 0) {
        return fail(ErrorCode::length_mismatch, active.data_start + active.emitted_bytes,
                    "stream chunk is not a whole number of typed elements");
    }
    const std::uint64_t count = bytes / width;
    const std::uint64_t event_offset =
        active.data_start + active.emitted_bytes;

    bool emitted = true;
    if (active.purpose == Purpose::sparse_ir ||
        active.purpose == Purpose::sparse_jc) {
        SparseIndexChunkEvent event_data;
        event_data.role = active.purpose == Purpose::sparse_ir
                              ? SparseIndexRole::row_indices
                              : SparseIndexRole::column_pointers;
        event_data.element_type = active.type;
        event_data.first_element = active.emitted_elements;
        event_data.count = count;
        event_data.source_bytes = bytes;
        event_data.data = data;
        emitted = emit(EventKind::sparse_index_chunk, event_offset,
                       frames.back().depth, EventData(std::move(event_data)));
    } else {
        NumericChunkEvent event_data;
        event_data.role =
            active.purpose == Purpose::numeric_imag
                ? NumericRole::matrix_imag
                : active.purpose == Purpose::char_data
                      ? NumericRole::char_data
                      : active.purpose == Purpose::sparse_real
                            ? NumericRole::sparse_real
                            : active.purpose == Purpose::sparse_imag
                                  ? NumericRole::sparse_imag
                                  : NumericRole::matrix_real;
        event_data.element_type = active.type;
        event_data.first_element = active.emitted_elements;
        event_data.count = count;
        event_data.source_bytes = bytes;
        event_data.data = data;
        emitted = emit(EventKind::numeric_chunk, event_offset,
                       frames.back().depth, EventData(std::move(event_data)));
    }
    if (!emitted) {
        return false;
    }
    active.emitted_bytes += bytes;
    active.emitted_elements += count;
    return true;
}

bool StreamParser::Impl::consume_stream() {
    const std::size_t width = element_width(active.type);
    if (width == 0 || active.chunk_bytes == 0) {
        return fail(ErrorCode::internal_error, position,
                    "invalid streaming element width");
    }
    const bool need_swap = file_little != host_little;
    bool progressed = false;

    while (active.remaining > 0 && available > 0) {
        const std::size_t room = active.chunk_bytes - active.chunk_fill;
        const bool input_suitably_aligned =
            reinterpret_cast<std::uintptr_t>(input) %
                alignof(std::max_align_t) ==
            0;
        if (active.chunk_fill == 0 && !need_swap &&
            input_suitably_aligned &&
            available >= active.chunk_bytes &&
            active.remaining >= active.chunk_bytes) {
            const std::uint64_t source_offset =
                active.data_start + active.emitted_bytes;
            if (!validate_buffer_values(input, active.chunk_bytes,
                                        source_offset)) {
                return false;
            }
            if (!emit_stream_chunk(input, active.chunk_bytes)) {
                return false;
            }
            input += active.chunk_bytes;
            available -= active.chunk_bytes;
            position += active.chunk_bytes;
            active.remaining -= active.chunk_bytes;
            progressed = true;
            continue;
        }

        const std::size_t take = static_cast<std::size_t>(
            std::min<std::uint64_t>(
                std::min<std::size_t>(room, available), active.remaining));
        std::memcpy(chunk_stage.data() + active.chunk_fill, input, take);
        input += take;
        available -= take;
        position += take;
        active.remaining -= take;
        active.chunk_fill += take;
        progressed = true;

        if (active.chunk_fill == active.chunk_bytes ||
            active.remaining == 0) {
            const std::size_t bytes = active.chunk_fill;
            const std::uint64_t source_offset =
                active.data_start + active.emitted_bytes;
            if (!validate_buffer_values(chunk_stage.data(), bytes,
                                        source_offset)) {
                return false;
            }
            if (need_swap) {
                for (std::size_t offset = 0; offset < bytes; offset += width) {
                    swap_element_bytes(chunk_stage.data() + offset, width);
                }
            }
            if (!emit_stream_chunk(chunk_stage.data(), bytes)) {
                return false;
            }
            active.chunk_fill = 0;
        }
    }

    if (active.remaining == 0 && active.chunk_fill == 0) {
        return finish_active_element();
    }
    return progressed;
}

bool StreamParser::Impl::finish_stream() {
    if (active.chunk_fill != 0) {
        return fail(ErrorCode::internal_error, position,
                    "stream ended with an unflushed partial chunk");
    }
    Frame& frame = frames.back();
    switch (active.purpose) {
        case Purpose::numeric_real:
            if (frame.complex) {
                frame.phase = FramePhase::numeric_imag;
            } else {
                frame.phase = FramePhase::done;
                frame.data_done = true;
            }
            break;
        case Purpose::numeric_imag:
            frame.phase = FramePhase::done;
            frame.data_done = true;
            break;
        case Purpose::char_data:
            frame.phase = FramePhase::done;
            frame.data_done = true;
            break;
        case Purpose::sparse_ir:
            frame.sparse_ir_count = active.emitted_elements;
            frame.phase = FramePhase::sparse_jc;
            break;
        case Purpose::sparse_jc:
            if (frame.last_jc > frame.nzmax) {
                return fail(ErrorCode::invalid_sparse_index,
                            active.data_end == 0 ? 0 : active.data_end - 1,
                            "final sparse column pointer exceeds nzmax");
            }
            if (frame.sparse_ir_count != frame.last_jc) {
                return fail(ErrorCode::length_mismatch,
                            active.data_end == 0 ? 0 : active.data_end - 1,
                            "sparse row-index count does not match the final column pointer");
            }
            frame.sparse_nnz = frame.last_jc;
            frame.phase = FramePhase::sparse_real;
            break;
        case Purpose::sparse_real:
            frame.sparse_data_count = active.emitted_elements;
            if (frame.complex) {
                frame.phase = FramePhase::sparse_imag;
            } else {
                frame.phase = FramePhase::done;
                frame.data_done = true;
            }
            break;
        case Purpose::sparse_imag:
            frame.phase = FramePhase::done;
            frame.data_done = true;
            break;
        case Purpose::none:
        case Purpose::flags:
        case Purpose::dimensions:
        case Purpose::name:
        case Purpose::struct_field_length:
        case Purpose::struct_field_names:
        case Purpose::object_class_name:
            return fail(ErrorCode::internal_error, active.tag_offset,
                        "non-streamed element reached the streaming completion path");
    }
    return true;
}

bool StreamParser::Impl::start_padding(std::uint64_t target,
                                        bool then_after_block) {
    if (target < position) {
        return fail(ErrorCode::internal_error, position,
                    "padding target precedes the current stream position");
    }
    pad_target = target;
    pad_then_after_block = then_after_block;
    if (target == position) {
        stage = then_after_block ? Stage::element_pad : Stage::block_pad;
        return then_after_block ? after_block(target) : true;
    }
    stage = then_after_block ? Stage::element_pad : Stage::block_pad;
    return true;
}

bool StreamParser::Impl::process_element_pad() {
    if (pad_target < position) {
        return fail(ErrorCode::internal_error, position,
                    "compact element padding target was passed");
    }
    while (position < pad_target && available > 0) {
        if (config.require_zero_padding && *input != 0) {
            return fail(ErrorCode::noncanonical_alignment, position,
                        "compact element padding byte is not zero");
        }
        ++input;
        --available;
        ++position;
    }
    if (position < pad_target) {
        return false;
    }
    return after_block(pad_target);
}

bool StreamParser::Impl::process_block_pad() {
    if (pad_target < position) {
        return fail(ErrorCode::internal_error, position,
                    "alignment padding target was passed");
    }
    while (position < pad_target && available > 0) {
        if (config.require_zero_padding && *input != 0) {
            return fail(ErrorCode::noncanonical_alignment, position,
                        "MAT alignment padding byte is not zero");
        }
        ++input;
        --available;
        ++position;
    }
    if (position < pad_target) {
        return false;
    }
    stage = Stage::need_tag;
    return true;
}

bool StreamParser::Impl::after_block(std::uint64_t block_end) {
    if (block_end < position) {
        return fail(ErrorCode::internal_error, position,
                    "completed element ends before the current stream position");
    }
    if (frames.empty()) {
        const std::uint64_t aligned = align8(block_end);
        stage = Stage::need_tag;
        if (aligned > block_end) {
            return start_padding(aligned, false);
        }
        return true;
    }

    Frame& parent = frames.back();
    if (block_end > parent.end) {
        return fail(ErrorCode::internal_error, block_end,
                    "completed element crosses its parent boundary");
    }
    if (block_end == parent.end) {
        stage = Stage::need_tag;
        return true;
    }

    const std::uint64_t aligned = align8(block_end);
    if (aligned > parent.end) {
        return fail(ErrorCode::noncanonical_alignment, block_end,
                    "not enough parent bytes remain for canonical 8-byte padding");
    }
    stage = Stage::need_tag;
    if (aligned > block_end) {
        return start_padding(aligned, false);
    }
    return true;
}

bool StreamParser::Impl::close_frame() {
    if (frames.empty()) {
        return fail(ErrorCode::internal_error, position,
                    "attempted to close a matrix frame when none is open");
    }
    Frame frame = std::move(frames.back());
    frames.pop_back();

    MatrixEndEvent event_data;
    event_data.tag_offset = frame.tag_offset;
    event_data.data_offset = frame.data_offset;
    event_data.payload_size = frame.end - frame.data_offset;
    if (!emit(EventKind::matrix_end, frame.end, frame.depth,
              EventData(std::move(event_data)))) {
        return false;
    }
    return after_block(frame.end);
}

bool StreamParser::Impl::frame_is_complete(const Frame& frame) const {
    if (!frame.flags_seen || !frame.dimensions_seen || !frame.name_seen) {
        return false;
    }
    switch (frame.cls) {
        case MatrixClass::cell:
            return frame.child_index == frame.element_count;
        case MatrixClass::struct_:
        case MatrixClass::object:
            return frame.field_table_ready &&
                   frame.child_index == frame.struct_values_expected;
        case MatrixClass::char_:
        case MatrixClass::double_:
        case MatrixClass::single:
        case MatrixClass::int8:
        case MatrixClass::uint8:
        case MatrixClass::int16:
        case MatrixClass::uint16:
        case MatrixClass::int32:
        case MatrixClass::uint32:
        case MatrixClass::int64:
        case MatrixClass::uint64:
            if (frame.data_done || frame.phase == FramePhase::done) {
                return true;
            }
            if (frame.element_count == 0 &&
                (frame.phase == FramePhase::numeric_real ||
                 frame.phase == FramePhase::numeric_imag)) {
                return true;
            }
            return false;
        case MatrixClass::sparse:
            return frame.phase == FramePhase::done;
    }
    return false;
}

StreamParser::StreamParser(EventCallback callback, ParserConfig config)
    : impl_(std::make_unique<Impl>(std::move(callback), config)) {}

StreamParser::~StreamParser() = default;

StreamParser::StreamParser(StreamParser&& other) noexcept = default;

StreamParser& StreamParser::operator=(StreamParser&& other) noexcept = default;

bool StreamParser::feed(const void* data, std::size_t size) {
    if (!impl_ || size == 0) {
        return impl_ && !impl_->failed_flag && !impl_->stopped_flag &&
               !impl_->finished_flag;
    }
    if (!data) {
        impl_->fail(ErrorCode::internal_error, impl_->position,
                    "feed received a null pointer with a non-zero byte count");
        return false;
    }
    if (impl_->failed_flag || impl_->stopped_flag || impl_->finished_flag) {
        return false;
    }

    impl_->received += size;
    impl_->input = static_cast<const std::uint8_t*>(data);
    impl_->available = size;
    impl_->pump();
    impl_->input = nullptr;
    impl_->available = 0;
    return !impl_->failed_flag && !impl_->stopped_flag && !impl_->finished_flag;
}

bool StreamParser::finish() {
    if (!impl_) {
        return false;
    }
    if (impl_->finished_flag) {
        return true;
    }
    if (impl_->failed_flag || impl_->stopped_flag) {
        return false;
    }
    impl_->eof_requested = true;
    impl_->input = nullptr;
    impl_->available = 0;
    impl_->pump();

    if (impl_->failed_flag || impl_->stopped_flag) {
        return false;
    }
    if (impl_->stage == Impl::Stage::done) {
        impl_->finished_flag = true;
        return true;
    }
    if (impl_->stage == Impl::Stage::need_tag && impl_->frames.empty() &&
        impl_->tag_have == 0) {
        impl_->stage = Impl::Stage::done;
        impl_->finished_flag = true;
        return true;
    }

    impl_->fail(ErrorCode::truncated_input, impl_->position,
                "MAT-File stream ended before the current element was complete");
    return false;
}

bool StreamParser::failed() const noexcept {
    return impl_ && impl_->failed_flag;
}

bool StreamParser::stopped() const noexcept {
    return impl_ && impl_->stopped_flag;
}

bool StreamParser::finished() const noexcept {
    return impl_ && impl_->finished_flag;
}

const std::optional<ParseError>& StreamParser::error() const noexcept {
    static const std::optional<ParseError> empty;
    return impl_ ? impl_->parse_error : empty;
}

std::uint64_t StreamParser::bytes_received() const noexcept {
    return impl_ ? impl_->received : 0;
}

std::uint64_t StreamParser::bytes_consumed() const noexcept {
    return impl_ ? impl_->position : 0;
}

}  // namespace matstream

