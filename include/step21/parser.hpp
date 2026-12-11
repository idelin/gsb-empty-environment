#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace step21 {

// Byte offsets are zero based. Lines and columns are one based. Columns count
// bytes, not Unicode code points.
struct Location {
    std::uint64_t byte = 0;
    std::uint32_t line = 1;
    std::uint32_t column = 1;

    friend constexpr bool operator==(const Location&, const Location&) = default;
};

enum class SectionKind : std::uint8_t {
    Header,
    Data,
    Anchor,
    Reference
};

enum class ValueKind : std::uint8_t {
    Null,
    Derived,
    Integer,
    Real,
    String,
    Binary,
    Enumeration,
    Reference,
    Typed,
    List
};

struct BinaryValue {
    // Number of unused high-order bits in the first byte (0..3).
    std::uint8_t unused_bits = 0;
    std::vector<std::uint8_t> bytes;
    // Number of significant bits decoded from the literal.
    std::uint64_t bit_count = 0;

    [[nodiscard]] std::uint64_t bit_length() const noexcept { return bit_count; }
};

struct Value {
    ValueKind kind = ValueKind::Null;

    // String contents are decoded to UTF-8. Integer and real values retain
    // their exact source lexeme. Enumeration and typed values contain the
    // name without the surrounding dots/parentheses.
    std::string text;

    // Set for ValueKind::Reference.
    std::uint64_t reference = 0;

    // List items for ValueKind::List, or typed parameters for
    // ValueKind::Typed.
    std::vector<Value> values;

    BinaryValue binary;

    [[nodiscard]] bool is_null() const noexcept { return kind == ValueKind::Null; }
    [[nodiscard]] bool is_derived() const noexcept { return kind == ValueKind::Derived; }
    [[nodiscard]] bool is_list() const noexcept { return kind == ValueKind::List; }
    [[nodiscard]] bool is_typed() const noexcept { return kind == ValueKind::Typed; }

    [[nodiscard]] std::optional<std::int64_t> as_integer() const noexcept;
    [[nodiscard]] std::optional<double> as_real() const noexcept;
};

struct EntityPart {
    std::string name;
    std::vector<Value> parameters;
    Location location;
};

struct Entity {
    SectionKind section = SectionKind::Data;
    bool has_id = false;
    std::uint64_t id = 0;

    // Set for a simple entity instance. For a complex instance, `name` is
    // empty and `parts` contains the adjacent typed components.
    std::string name;
    std::vector<Value> parameters;

    bool is_complex = false;
    std::vector<EntityPart> parts;
    Location location;
};

enum class LinkTargetKind : std::uint8_t {
    Entity,
    Value,
    Resource
};

// ANCHOR and REFERENCE entries. ANCHOR entries normally target an entity;
// REFERENCE entries may target an entity, an @value, or a <resource URI>.
struct LinkEntry {
    SectionKind section = SectionKind::Anchor;
    std::string name;
    LinkTargetKind target_kind = LinkTargetKind::Entity;
    std::uint64_t target_id = 0;
    std::string resource;
    Location location;
};

struct SectionInfo {
    SectionKind kind = SectionKind::Header;
    Location location;
    std::vector<Value> parameters;
    std::uint64_t entity_count = 0;
};

struct DocumentInfo {
    std::uint64_t index = 0;
    Location location;
    std::uint64_t section_count = 0;
};

enum class ErrorCode : std::uint8_t {
    EmptyStream,
    ExpectedSignature,
    ExpectedHeader,
    MissingHeader,
    MissingEndSection,
    MissingEndFile,
    UnexpectedSectionEnd,
    UnexpectedToken,
    TruncatedStatement,
    MissingSemicolon,
    UnexpectedEndOfInput,
    InvalidReference,
    InvalidEntity,
    InvalidStatement,
    InvalidNumber,
    InvalidEnumeration,
    InvalidBinary,
    InvalidEscape,
    InvalidUnicodeEscape,
    UnterminatedString,
    UnterminatedBinary,
    UnterminatedComment,
    NestingTooDeep,
    TokenTooLarge,
    StatementTooLarge,
    ValueLimitExceeded,
    UnexpectedCharacter,
    InvalidLink,
    UnsupportedSection
};

struct Diagnostic {
    ErrorCode code = ErrorCode::InvalidStatement;
    std::string message;
    Location location;
    Location end_location;
    bool recovered = true;
};

struct Options {
    std::size_t max_nesting_depth = 128;
    std::size_t max_token_bytes = 4u * 1024u * 1024u;
    std::size_t max_statement_bytes = 8u * 1024u * 1024u;
    std::size_t max_values_per_statement = 65536;
    bool allow_utf8_bom = true;
    bool allow_concatenated_files = true;
    bool accept_lowercase_keywords = true;
    // When false, syntax and entity/link structure are still validated and
    // delivered, but parameter values are not materialized. This is useful
    // for indexing/scanning passes and for maximum throughput.
    bool materialize_values = true;
};

struct Statistics {
    std::uint64_t bytes_received = 0;
    std::uint64_t documents = 0;
    std::uint64_t sections = 0;
    std::uint64_t entities = 0;
    std::uint64_t anchors = 0;
    std::uint64_t references = 0;
    std::uint64_t diagnostics = 0;
};

class EventSink {
public:
    virtual ~EventSink() = default;

    virtual void on_document_begin(const DocumentInfo&) {}
    virtual void on_section_begin(const SectionInfo&) {}
    virtual void on_entity(Entity&&) {}
    virtual void on_anchor(const LinkEntry&) {}
    virtual void on_reference(const LinkEntry&) {}
    virtual void on_section_end(const SectionInfo&) {}
    virtual void on_document_end(const DocumentInfo&) {}
    virtual void on_diagnostic(const Diagnostic&) {}
};

class Parser {
public:
    explicit Parser(EventSink& sink, Options options = {});
    ~Parser();

    Parser(Parser&&) noexcept;
    Parser& operator=(Parser&&) noexcept;

    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;

    // Parsing is incremental and may be split at any byte, including in the
    // middle of a comment, string, escape, UTF-8 sequence, or line ending.
    void feed(std::string_view chunk);
    void feed(const char* data, std::size_t size);

    // Flushes lexical state and reports empty/truncated input. Idempotent.
    void finish();

    [[nodiscard]] bool finished() const noexcept;
    [[nodiscard]] bool empty_stream() const noexcept;
    [[nodiscard]] Location position() const noexcept;
    [[nodiscard]] const Statistics& statistics() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Convenience wrapper for callers that already have a complete buffer.
Statistics parse(std::string_view input, EventSink& sink, Options options = {});

} // namespace step21
