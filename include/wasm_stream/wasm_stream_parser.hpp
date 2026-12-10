#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace wasm_stream {

enum class ErrorCode : std::uint8_t {
    None = 0,
    TruncatedHeader,
    InvalidMagic,
    UnsupportedVersion,
    TruncatedSectionHeader,
    InvalidSectionId,
    SectionOrder,
    DuplicateSection,
    TruncatedLeb128,
    Leb128TooLong,
    Leb128Overflow,
    Leb128NonCanonical,
    SectionBudgetOverflow,
    TruncatedSectionPayload,
    UnexpectedTrailingBytes,
    InvalidTypeForm,
    InvalidValueType,
    InvalidLimitsFlags,
    InvalidImportKind,
    InvalidExportKind,
    InvalidMutability,
    TruncatedString,
    InvalidUtf8,
    MalformedExpression,
    UnsupportedSection,
    ParserFailed
};

[[nodiscard]] std::string_view error_code_name(ErrorCode code);

struct ParseError {
    ErrorCode code = ErrorCode::None;
    std::size_t offset = 0;
    std::size_t end_offset = 0;
    std::string message;

    bool operator==(const ParseError&) const = default;
};

enum class EventKind : std::uint8_t {
    ModuleHeader,
    SectionHeader,
    CustomName,
    SectionCount,
    Entry,
    SectionEnd,
    StreamEnd
};

enum class SectionId : std::uint8_t {
    Custom = 0,
    Type = 1,
    Import = 2,
    Function = 3,
    Table = 4,
    Memory = 5,
    Global = 6,
    Export = 7,
    Start = 8,
    Element = 9,
    Code = 10,
    Data = 11
};

enum class ValueTypeCode : std::uint8_t {
    I32 = 0x7F,
    I64 = 0x7E,
    F32 = 0x7D,
    F64 = 0x7C,
    Funcref = 0x70
};

struct LimitsInfo {
    std::uint8_t flags = 0;
    std::uint32_t minimum = 0;
    std::optional<std::uint32_t> maximum;

    bool operator==(const LimitsInfo&) const = default;
};

struct TypeSignatureInfo {
    std::uint8_t form = static_cast<std::uint8_t>(0x60);
    std::vector<std::uint8_t> parameters;
    std::vector<std::uint8_t> results;

    bool operator==(const TypeSignatureInfo&) const = default;
};

struct ImportInfo {
    std::string module_name;
    std::string field_name;
    std::uint8_t kind = 0;
    std::uint32_t type_index = 0;
    std::uint8_t element_type = 0;
    LimitsInfo limits;
    std::uint8_t value_type = 0;
    std::uint8_t mutability = 0;

    bool operator==(const ImportInfo&) const = default;
};

struct ExportInfo {
    std::string name;
    std::uint8_t kind = 0;
    std::uint32_t index = 0;

    bool operator==(const ExportInfo&) const = default;
};

struct CodeLocalGroupInfo {
    std::uint32_t count = 0;
    std::uint8_t value_type = 0;

    bool operator==(const CodeLocalGroupInfo&) const = default;
};

struct EntryInfo {
    std::uint8_t section_id = 0;
    std::uint32_t index = 0;
    std::size_t start_offset = 0;
    std::size_t header_end_offset = 0;
    std::size_t end_offset = 0;

    std::uint32_t count = 0;
    std::uint32_t value = 0;
    std::string name;

    TypeSignatureInfo type;
    ImportInfo import;
    ExportInfo export_;
    LimitsInfo limits;

    std::uint8_t value_type = 0;
    std::uint8_t mutability = 0;
    std::vector<std::uint8_t> value_types;
    std::vector<std::uint32_t> indices;
    std::vector<CodeLocalGroupInfo> local_groups;

    std::uint32_t body_size = 0;
    std::uint32_t data_size = 0;
    std::size_t payload_start_offset = 0;
    std::size_t payload_end_offset = 0;

    bool operator==(const EntryInfo&) const = default;
};

struct SectionInfo {
    std::uint8_t id = 0;
    std::size_t id_offset = 0;
    std::size_t size_offset = 0;
    std::size_t size_encoding_length = 0;
    std::uint32_t declared_size = 0;
    std::size_t payload_offset = 0;
    std::size_t end_offset = 0;

    bool operator==(const SectionInfo&) const = default;
};

struct ModuleHeaderInfo {
    std::uint32_t version = 1;
    std::size_t magic_offset = 0;
    std::size_t version_offset = 4;
    std::size_t end_offset = 8;

    bool operator==(const ModuleHeaderInfo&) const = default;
};

struct Event {
    std::uint64_t sequence = 0;
    EventKind kind = EventKind::Entry;
    std::size_t offset = 0;
    std::size_t end_offset = 0;
    std::uint8_t section_id = 0;
    std::uint32_t index = 0;

    ModuleHeaderInfo module_header;
    SectionInfo section;
    EntryInfo entry;

    std::uint32_t count = 0;
    std::uint32_t value = 0;
    std::string name;

    bool operator==(const Event&) const = default;
};

struct FeedResult {
    std::vector<Event> events;
    std::optional<ParseError> error;

    bool operator==(const FeedResult&) const = default;
};

struct ParseTrace {
    std::vector<Event> events;
    std::optional<ParseError> error;

    bool operator==(const ParseTrace&) const = default;
};

class WasmStreamParser {
public:
    struct State;

    WasmStreamParser();
    ~WasmStreamParser();

    WasmStreamParser(const WasmStreamParser&) = delete;
    WasmStreamParser& operator=(const WasmStreamParser&) = delete;
    WasmStreamParser(WasmStreamParser&&) noexcept;
    WasmStreamParser& operator=(WasmStreamParser&&) noexcept;

    [[nodiscard]] FeedResult feed(std::span<const std::uint8_t> chunk);
    [[nodiscard]] FeedResult feed(const void* data, std::size_t size);
    [[nodiscard]] FeedResult finish();

    [[nodiscard]] const std::optional<ParseError>& error() const noexcept;
    [[nodiscard]] bool failed() const noexcept;
    [[nodiscard]] std::size_t bytes_seen() const noexcept;

private:
    State* state_;
};

[[nodiscard]] ParseTrace parse_wasm_stream(std::span<const std::uint8_t> bytes);
[[nodiscard]] ParseTrace parse_wasm_stream(const void* bytes, std::size_t size);

}  // namespace wasm_stream
