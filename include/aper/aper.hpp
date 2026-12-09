#ifndef APER_APER_HPP
#define APER_APER_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace aper {

// ---------------------------------------------------------------------------
// Schema model
// ---------------------------------------------------------------------------

enum class TypeKind {
    Boolean,
    Null,
    Integer,
    Enumerated,
    BitString,
    OctetString,
    Sequence,
    Choice,
    SequenceOf,
    OpenType
};

struct Type;
using TypePtr = std::shared_ptr<const Type>;

struct Component {
    std::string name;
    TypePtr type;
    bool optional = false;
    bool extension = false;
};

struct Type {
    TypeKind kind = TypeKind::Null;
    std::string name;

    // INTEGER constraints.  With both bounds the type is constrained; with
    // only a lower bound it is semi-constrained; with neither it is
    // unconstrained.  MAX is represented by an absent upper bound.
    int64_t lower = 0;
    int64_t upper = 0;
    bool has_lower = false;
    bool has_upper = false;
    bool extensible = false;

    // BIT STRING / OCTET STRING / SEQUENCE OF size or count constraints.
    uint64_t size_lower = 0;
    uint64_t size_upper = 0;
    bool has_size_lower = false;
    bool has_size_upper = false;
    bool fixed_size = false;
    bool size_extensible = false;

    // ENUMERATED names.  Root values start at zero.  Extension values are
    // ordered after the root values.
    std::vector<std::string> enum_names;
    std::vector<std::string> extension_enum_names;

    // SEQUENCE.
    std::vector<Component> components;
    std::vector<Component> extension_additions;
    bool sequence_extensible = false;

    // CHOICE.
    std::vector<Component> alternatives;
    std::vector<Component> extension_alternatives;
    bool choice_extensible = false;

    // SEQUENCE OF.
    TypePtr element;
};

namespace types {

TypePtr boolean();
TypePtr null();

TypePtr integer(int64_t lower, int64_t upper, bool extensible = false);
TypePtr semi_constrained_integer(int64_t lower, bool extensible = false);
TypePtr unconstrained_integer(bool extensible = false);

TypePtr enumerated(std::vector<std::string> names,
                   bool extensible = false,
                   std::vector<std::string> extension_names = {});

// SIZE(lower..upper).  Pass std::nullopt for an absent lower or upper bound.
TypePtr bit_string(std::optional<uint64_t> lower,
                   std::optional<uint64_t> upper,
                   bool extensible = false);
TypePtr bit_string(uint64_t lower, uint64_t upper, bool extensible = false);
TypePtr fixed_bit_string(uint64_t size, bool extensible = false);

TypePtr octet_string(std::optional<uint64_t> lower,
                     std::optional<uint64_t> upper,
                     bool extensible = false);
TypePtr octet_string(uint64_t lower, uint64_t upper, bool extensible = false);
TypePtr fixed_octet_string(uint64_t size, bool extensible = false);

TypePtr sequence(std::vector<Component> root_components,
                 std::vector<Component> extension_additions = {},
                 bool extensible = false);
TypePtr choice(std::vector<Component> root_alternatives,
               std::vector<Component> extension_alternatives = {},
               bool extensible = false);
TypePtr sequence_of(TypePtr element,
                    std::optional<uint64_t> lower = std::nullopt,
                    std::optional<uint64_t> upper = std::nullopt,
                    bool extensible = false);
TypePtr open_type();

Component field(std::string name, TypePtr type, bool optional = false);
Component extension_field(std::string name, TypePtr type,
                          bool optional = true);
Component alternative(std::string name, TypePtr type);

}  // namespace types

// ---------------------------------------------------------------------------
// Decoded values
// ---------------------------------------------------------------------------

struct BitSpan {
    // Half-open bit interval [start, end) measured from the beginning of the
    // first byte supplied to the decoder.
    uint64_t start = 0;
    uint64_t end = 0;

    uint64_t size() const { return end > start ? end - start : 0; }
};

struct BitStringValue {
    uint64_t bit_length = 0;
    std::vector<uint8_t> data;  // MSB-first, first bit is bit 0 of the value

    bool bit(uint64_t index) const {
        if (index >= bit_length) return false;
        return ((data[static_cast<size_t>(index >> 3)] >>
                 (7 - static_cast<unsigned>(index & 7))) &
                1u) != 0;
    }
};

struct OctetStringValue {
    std::vector<uint8_t> data;
};

struct Field;

struct Value {
    TypeKind kind = TypeKind::Null;
    std::string type_name;

    bool boolean_value = false;

    // For INTEGER.  integer is always the mathematical value when it fits in
    // int64_t.  unsigned_integer additionally exposes the exact non-negative
    // magnitude for large constrained offsets.
    int64_t integer = 0;
    uint64_t unsigned_integer = 0;
    bool integer_fits_int64 = true;

    // For ENUMERATED.
    uint64_t enum_index = 0;
    std::string enum_name;

    std::shared_ptr<const BitStringValue> bit_string;
    std::shared_ptr<const OctetStringValue> octet_string;
    std::shared_ptr<const OctetStringValue> open_type;

    std::vector<Field> fields;
    std::vector<Value> elements;

    // For CHOICE.  selected is null when the selected alternative was not
    // part of the known schema (forward-compatible extension alternative).
    uint32_t selected_index = 0;
    std::string selected_name;
    std::shared_ptr<const Value> selected;

    BitSpan encoded_bits;
    BitSpan value_bits;
};

struct Field {
    std::string name;
    uint32_t index = 0;
    bool present = false;
    bool extension = false;
    Value value;
};

// ---------------------------------------------------------------------------
// Errors
// ---------------------------------------------------------------------------

enum class ErrorCode {
    None = 0,
    UnexpectedEndOfStream,
    InvalidLengthDeterminant,
    LengthOutOfRange,
    ValueOutOfRange,
    TruncatedPresenceBitmap,
    TruncatedExtensionBitmap,
    MaxNestingDepthExceeded,
    NonCanonicalPadding,
    InvalidChoiceIndex,
    InvalidEnumerationIndex,
    InvalidOpenType,
    OpenTypeContentMismatch,
    TrailingData,
    MessageTooLarge,
    ResourceLimit,
    InvalidSchema,
    InternalError
};

const char* error_code_name(ErrorCode code);

struct DecodeError {
    ErrorCode code = ErrorCode::None;

    // Absolute zero-based bit number of the first offending bit.  For errors
    // located in a byte, byte_offset is that byte and bit_in_byte is the
    // MSB-first bit position within it (0..7).
    uint64_t bit_offset = 0;
    uint64_t byte_offset = 0;
    uint32_t bit_in_byte = 0;

    std::string path;
    std::string message;

    bool ok() const { return code == ErrorCode::None; }
};

// ---------------------------------------------------------------------------
// Decoder
// ---------------------------------------------------------------------------

enum class Status {
    Ok = 0,
    NeedMoreData,
    Error,
    Finished
};

struct FeedResult {
    Status status = Status::Ok;
    uint64_t accepted_bytes = 0;
    uint64_t completed_messages = 0;

    bool ok() const { return status == Status::Ok || status == Status::NeedMoreData; }
    bool failed() const { return status == Status::Error; }
};

struct Event;
using EventSink = std::function<void(const Event&)>;

enum class EventKind {
    MessageBegin,
    MessageEnd,
    ContainerBegin,
    ContainerEnd,
    FieldValue,
    PresenceBitmap,
    ExtensionBitmap,
    ExtensionBegin,
    ExtensionEnd,
    UnknownExtension
};

struct Event {
    EventKind kind = EventKind::MessageBegin;
    std::string path;
    std::string name;
    uint32_t index = 0;
    uint32_t depth = 0;
    bool extension = false;
    bool known = true;

    BitSpan encoded_bits;
    BitSpan value_bits;

    std::shared_ptr<const BitStringValue> bitmap;
    Value value;
};

struct DecoderOptions {
    // Recursive composite / open type nesting limit.
    uint32_t max_depth = 64;

    // Limits chosen to keep a long-running decoder comfortably below 64 MiB
    // even when input is supplied in very large transport chunks.
    uint64_t max_value_bytes = 16ull * 1024 * 1024;
    uint64_t max_message_bytes = 32ull * 1024 * 1024;
    uint64_t max_extension_bitmap_bits = 1ull << 16;

    // Reject non-zero PER alignment / bit-string padding bits.
    bool strict_padding = true;

    // If false, field values are not placed in Event::value.  The final
    // MessageEnd event still carries the completed root value.
    bool emit_value_events = true;
    bool emit_container_events = true;

    // Input is appended to the internal look-ahead buffer in slices of this
    // size, so a single enormous feed() call does not have to be copied at
    // once.
    size_t feed_quantum = 256u * 1024u;

    // Internal: used by open-type recursion.
    bool single_message = false;
};

class Decoder {
public:
    explicit Decoder(TypePtr root, DecoderOptions options = DecoderOptions());
    Decoder(TypePtr root, EventSink sink,
            DecoderOptions options = DecoderOptions());
    ~Decoder();

    Decoder(Decoder&&) noexcept;
    Decoder& operator=(Decoder&&) noexcept;

    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    void set_sink(EventSink sink);

    FeedResult feed(const void* data, size_t size);
    FeedResult feed(const std::vector<uint8_t>& data);
    FeedResult feed(const std::string& data);
    Status feed_byte(uint8_t byte);
    Status finish();

    bool failed() const;
    const DecodeError& error() const;

    // Absolute number of bits consumed from the beginning of the input.
    uint64_t bits_consumed() const;
    uint64_t messages_completed() const;

    // Root value of the most recently completed message (null before one is
    // completed).  The value is replaced, not accumulated, on every message.
    const Value* last_message() const;

    // Drop all parser state and input.  Schema and sink are retained.
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Convenience helpers for bounded inputs.  decode_one expects exactly one
// complete encoding followed only by the mandatory outer zero padding.
std::optional<Value> decode_one(const TypePtr& root,
                                const void* data,
                                size_t size,
                                DecodeError* error = nullptr,
                                DecoderOptions options = DecoderOptions());

std::vector<Value> decode_all(const TypePtr& root,
                              const void* data,
                              size_t size,
                              DecodeError* error = nullptr,
                              DecoderOptions options = DecoderOptions());

}  // namespace aper

#endif  // APER_APER_HPP
