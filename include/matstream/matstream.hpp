#ifndef MATSTREAM_MATSTREAM_HPP
#define MATSTREAM_MATSTREAM_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace matstream {

inline constexpr std::uint32_t kHeaderSize = 128;

enum class Endianness : std::uint8_t {
    little,
    big,
};

enum class ElementType : std::uint32_t {
    int8 = 1,
    uint8 = 2,
    int16 = 3,
    uint16 = 4,
    int32 = 5,
    uint32 = 6,
    single = 7,
    double_ = 9,
    int64 = 12,
    uint64 = 13,
    matrix = 14,
    compressed = 15,
    utf8 = 16,
    utf16 = 17,
    utf32 = 18,
};

enum class MatrixClass : std::uint32_t {
    cell = 1,
    struct_ = 2,
    object = 3,
    char_ = 4,
    sparse = 5,
    double_ = 6,
    single = 7,
    int8 = 8,
    uint8 = 9,
    int16 = 10,
    uint16 = 11,
    int32 = 12,
    uint32 = 13,
    int64 = 14,
    uint64 = 15,
};

enum class NumericRole : std::uint8_t {
    matrix_real,
    matrix_imag,
    char_data,
    sparse_real,
    sparse_imag,
};

enum class SparseIndexRole : std::uint8_t {
    row_indices,
    column_pointers,
};

enum class EventKind : std::uint8_t {
    file_header,
    matrix_begin,
    array_flags,
    dimensions,
    array_name,
    numeric_chunk,
    sparse_index_chunk,
    cell_element,
    struct_field_table,
    struct_field,
    matrix_end,
    error,
};

enum class ErrorCode : std::uint8_t {
    invalid_version,
    invalid_endian_marker,
    invalid_element_type,
    unsupported_compressed_element,
    malformed_element,
    element_out_of_bounds,
    noncanonical_alignment,
    nesting_too_deep,
    metadata_limit_exceeded,
    invalid_array_flags,
    invalid_matrix_structure,
    length_mismatch,
    invalid_dimension,
    invalid_sparse_index,
    truncated_input,
    internal_error,
};

struct FileHeaderEvent {
    Endianness endianness = Endianness::little;
    std::uint16_t version = 0;
    std::string descriptive_text;
};

struct MatrixBeginEvent {
    std::uint64_t tag_offset = 0;
    std::uint64_t data_offset = 0;
    std::uint64_t payload_size = 0;
    std::uint16_t depth = 0;
    bool top_level = false;
};

struct ArrayFlagsEvent {
    std::uint32_t flags = 0;
    MatrixClass matrix_class = MatrixClass::double_;
    bool complex = false;
    bool logical = false;
    bool global = false;
    std::uint32_t nzmax = 0;
};

struct DimensionsEvent {
    std::vector<std::uint64_t> dimensions;
    std::uint64_t element_count = 0;
};

struct ArrayNameEvent {
    std::string name;
};

struct NumericChunkEvent {
    NumericRole role = NumericRole::matrix_real;
    ElementType element_type = ElementType::double_;
    std::uint64_t first_element = 0;
    std::uint64_t count = 0;
    std::uint64_t source_bytes = 0;
    const void* data = nullptr;

    template <typename T>
    const T* values() const noexcept {
        return static_cast<const T*>(data);
    }
};

struct SparseIndexChunkEvent {
    SparseIndexRole role = SparseIndexRole::row_indices;
    ElementType element_type = ElementType::int32;
    std::uint64_t first_element = 0;
    std::uint64_t count = 0;
    std::uint64_t source_bytes = 0;
    const void* data = nullptr;

    template <typename T>
    const T* values() const noexcept {
        return static_cast<const T*>(data);
    }
};

struct CellElementEvent {
    std::uint64_t index = 0;
    std::uint64_t cell_count = 0;
};

struct StructFieldTableEvent {
    std::uint32_t field_name_length = 0;
    std::uint64_t field_count = 0;
    std::uint64_t struct_element_count = 0;
    const std::uint8_t* names = nullptr;
    std::uint64_t names_size = 0;
};

struct StructFieldEvent {
    std::uint64_t value_index = 0;
    std::uint64_t struct_element_index = 0;
    std::uint64_t field_index = 0;
    std::string name;
};

struct MatrixEndEvent {
    std::uint64_t tag_offset = 0;
    std::uint64_t data_offset = 0;
    std::uint64_t payload_size = 0;
};

struct ErrorEvent {
    ErrorCode code = ErrorCode::internal_error;
    std::uint64_t offset = 0;
    std::string message;
};

using EventData = std::variant<
    FileHeaderEvent,
    MatrixBeginEvent,
    ArrayFlagsEvent,
    DimensionsEvent,
    ArrayNameEvent,
    NumericChunkEvent,
    SparseIndexChunkEvent,
    CellElementEvent,
    StructFieldTableEvent,
    StructFieldEvent,
    MatrixEndEvent,
    ErrorEvent>;

struct Event {
    EventKind kind = EventKind::error;
    std::uint64_t ordinal = 0;
    std::uint64_t offset = 0;
    std::uint16_t depth = 0;
    EventData data;
};

struct ParseError {
    ErrorCode code = ErrorCode::internal_error;
    std::uint64_t offset = 0;
    std::string message;
};

struct ParserConfig {
    // Numeric/index data is emitted in deterministic chunks of at most this
    // size. Chunk boundaries are derived from payload offsets, not feed calls.
    std::size_t numeric_chunk_bytes = 64u * 1024u;
    std::uint32_t max_nesting = 64;
    std::size_t max_dimensions = 64;
    // Bounds the parser-owned metadata workspace (names, dimensions and struct
    // field-name tables). It does not bound streamed numeric payloads.
    std::size_t max_metadata_bytes = 16u * 1024u * 1024u;
    bool require_zero_padding = true;
};

using EventCallback = std::function<bool(const Event&)>;

std::string_view to_string(ElementType value) noexcept;
std::string_view to_string(MatrixClass value) noexcept;
std::string_view to_string(NumericRole value) noexcept;
std::string_view to_string(SparseIndexRole value) noexcept;
std::string_view to_string(ErrorCode value) noexcept;

class StreamParser {
public:
    explicit StreamParser(EventCallback callback, ParserConfig config = {});
    ~StreamParser();

    StreamParser(StreamParser&&) noexcept;
    StreamParser& operator=(StreamParser&&) noexcept;

    StreamParser(const StreamParser&) = delete;
    StreamParser& operator=(const StreamParser&) = delete;

    // Incrementally consumes bytes. All callback events are delivered
    // synchronously. Returns false after a parse error, EOF finalization or a
    // consumer callback that returned false.
    bool feed(const void* data, std::size_t size);

    // Declares that no more bytes will arrive. Returns true only when the input
    // ended on a legal MAT-File boundary.
    bool finish();

    bool failed() const noexcept;
    bool stopped() const noexcept;
    bool finished() const noexcept;
    const std::optional<ParseError>& error() const noexcept;
    std::uint64_t bytes_received() const noexcept;
    std::uint64_t bytes_consumed() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

using Parser = StreamParser;
using MatStreamParser = StreamParser;
using MatFileParser = StreamParser;
using MatParser = StreamParser;

}  // namespace matstream

#endif
