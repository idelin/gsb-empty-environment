#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace gguf_stream {

inline constexpr uint32_t kGgufMagic = 0x46554747u;  // Little-endian encoding of "GGUF"
inline constexpr uint32_t kDefaultAlignment = 32;
inline constexpr uint32_t kHardMaxArrayDepth = 16;
inline constexpr uint32_t kHardMaxTensorDims = 4;
inline constexpr uint32_t kStringBlockBytes = 1024;
inline constexpr uint32_t kPayloadBlockBytes = 4096;

enum class Status : uint8_t { NeedsData, Complete, Failed };

enum class ErrorCode : uint8_t {
    None = 0,
    InvalidConfiguration,
    BadMagic,
    UnsupportedVersion,
    CountTooLarge,
    InvalidValueType,
    InvalidUtf8,
    DepthExceeded,
    ArrayLengthTooLarge,
    InvalidTensorDimensions,
    TensorSizeOverflow,
    StreamOverflow,
    UnknownTensorType,
    InvalidAlignment,
    TensorOffsetAlignment,
    TensorOffsetDiscontinuity,
    PaddingByteMismatch,
    MissingTensorLayout,
    TrailingData,
    Truncated,
};

enum class ValueType : uint32_t {
    UInt8 = 0,
    Int8 = 1,
    UInt16 = 2,
    Int16 = 3,
    UInt32 = 4,
    Int32 = 5,
    Float32 = 6,
    Bool = 7,
    String = 8,
    Array = 9,
    UInt64 = 10,
    Int64 = 11,
    Float64 = 12,
};

enum class StringSlot : uint8_t {
    MetadataKey,
    MetadataString,
    ArrayString,
    TensorName,
};

enum class PaddingLocation : uint8_t {
    Header,
    BetweenTensors,
};

struct ParseError {
    ErrorCode code = ErrorCode::None;
    uint64_t offset = 0;
    const char* message = nullptr;
};

struct HeaderInfo {
    uint32_t version = 0;
    uint64_t tensor_count = 0;
    uint64_t metadata_count = 0;
    uint64_t header_end_offset = 0;
};

struct StringBeginInfo {
    StringSlot slot = StringSlot::MetadataKey;
    uint64_t owner_index = 0;
    uint64_t declared_length = 0;
    std::span<const uint64_t> path;
};

struct StringDataInfo {
    StringSlot slot = StringSlot::MetadataKey;
    uint64_t owner_index = 0;
    uint64_t chunk_index = 0;
    bool last = false;
    std::span<const char> data;
};

struct StringEndInfo {
    StringSlot slot = StringSlot::MetadataKey;
    uint64_t owner_index = 0;
    uint64_t length = 0;
};

struct ValueTypeInfo {
    uint64_t metadata_index = 0;
    ValueType type = ValueType::UInt8;
};

struct ScalarInfo {
    uint64_t metadata_index = 0;
    uint64_t element_index = UINT64_MAX;
    std::span<const uint64_t> path;
    ValueType type = ValueType::UInt8;
    uint64_t bits = 0;
};

struct ArrayBeginInfo {
    uint64_t metadata_index = 0;
    uint32_t depth = 0;
    ValueType element_type = ValueType::UInt8;
    uint64_t length = 0;
};

struct ArrayEndInfo {
    uint64_t metadata_index = 0;
    uint32_t depth = 0;
    uint64_t length = 0;
};

struct AlignmentInfo {
    uint32_t alignment = kDefaultAlignment;
    uint64_t metadata_index = 0;
};

struct TensorInfo {
    uint64_t index = 0;
    uint64_t name_length = 0;
    uint32_t ndims = 0;
    std::span<const uint64_t> dims;
    uint32_t ggml_type = 0;
    uint64_t offset = 0;
    uint64_t payload_bytes = 0;
    bool size_known = false;
};

struct PaddingInfo {
    PaddingLocation location = PaddingLocation::Header;
    uint64_t tensor_index = UINT64_MAX;
    uint64_t start_offset = 0;
    uint64_t data_relative_offset = 0;
    uint64_t length = 0;
    uint64_t fnv1a64 = 0;
    uint32_t alignment = kDefaultAlignment;
    bool all_zero = true;
};

struct PayloadStartInfo {
    uint64_t tensor_index = 0;
    uint64_t offset = 0;
    uint64_t bytes = 0;
    uint32_t ggml_type = 0;
};

struct PayloadDataInfo {
    uint64_t tensor_index = 0;
    uint64_t block_index = 0;
    uint64_t fnv1a64 = 0;
    std::span<const std::byte> data;
};

struct PayloadEndInfo {
    uint64_t tensor_index = 0;
    uint64_t bytes = 0;
    uint64_t fnv1a64 = 0;
};

struct ValidationReport {
    uint64_t bytes_consumed = 0;
    uint64_t metadata_count = 0;
    uint64_t tensor_count = 0;
    uint32_t alignment = kDefaultAlignment;
    uint64_t padding_bytes = 0;
    uint64_t payload_bytes = 0;
    bool strict_offsets = true;
    bool zero_padding_required = true;
};

struct TensorLayoutEntry {
    uint64_t index = 0;
    uint32_t ndims = 0;
    std::array<uint64_t, kHardMaxTensorDims> dims{};
    uint32_t ggml_type = 0;
    uint64_t offset = 0;
    uint64_t payload_bytes = 0;
    bool size_known = false;
};

class TensorLayoutSource {
public:
    virtual ~TensorLayoutSource() = default;
    virtual const TensorLayoutEntry* tensor_layout(uint64_t index) const = 0;
};

using TensorSizeResolver = bool (*)(uint32_t ggml_type,
                                     std::span<const uint64_t> dims,
                                     uint64_t& payload_bytes) noexcept;

bool default_tensor_size(uint32_t ggml_type,
                         std::span<const uint64_t> dims,
                         uint64_t& payload_bytes) noexcept;

struct Config {
    uint32_t alignment = kDefaultAlignment;
    bool honor_metadata_alignment = true;
    bool require_zero_padding = true;
    bool strict_offsets = true;
    uint64_t max_metadata_count = 1'000'000;
    uint64_t max_tensor_count = 1'000'000;
    uint64_t max_array_length = 16'000'000;
    uint32_t max_array_depth = kHardMaxArrayDepth;
    uint32_t max_tensor_dims = kHardMaxTensorDims;
    uint64_t max_alignment = 1u << 20;
    TensorSizeResolver tensor_size_resolver = &default_tensor_size;
};

class EventHandler {
public:
    virtual ~EventHandler() = default;

    virtual void on_header(const HeaderInfo&) {}
    virtual void on_string_begin(const StringBeginInfo&) {}
    virtual void on_string_data(const StringDataInfo&) {}
    virtual void on_string_end(const StringEndInfo&) {}
    virtual void on_value_type(const ValueTypeInfo&) {}
    virtual void on_scalar(const ScalarInfo&) {}
    virtual void on_array_begin(const ArrayBeginInfo&) {}
    virtual void on_array_end(const ArrayEndInfo&) {}
    virtual void on_alignment_changed(const AlignmentInfo&) {}
    virtual void on_tensor_info(const TensorInfo&) {}
    virtual void on_padding(const PaddingInfo&) {}
    virtual void on_tensor_payload_start(const PayloadStartInfo&) {}
    virtual void on_tensor_data(const PayloadDataInfo&) {}
    virtual void on_tensor_payload_end(const PayloadEndInfo&) {}
    virtual void on_complete(const ValidationReport&) {}
};

// Incremental, bounded-memory GGUF state machine.
//
// A Parser owns only fixed-size assembly blocks and a depth-16 explicit array
// stack. It never allocates storage proportional to a declared count. Event
// spans are valid only for the duration of the corresponding callback.
class Parser {
public:
    Parser(Config config, EventHandler& handler, TensorLayoutSource* layout = nullptr);

    Status feed(std::span<const std::byte> chunk);
    Status finish();
    void reset();

    const ParseError& error() const noexcept { return error_; }
    uint64_t bytes_consumed() const noexcept { return stream_offset_; }
    uint32_t active_alignment() const noexcept { return alignment_; }

private:
    enum class Phase : uint8_t {
        ReadFixed,
        ReadString,
        ReadPadding,
        ReadPayload,
        Complete,
    };

    enum class Field : uint8_t {
        Magic,
        Version,
        TensorCount,
        MetadataCount,
        KeyLength,
        MetadataValueType,
        MetadataStringLength,
        MetadataScalar,
        ArrayType,
        ArrayLength,
        ArrayScalar,
        ArrayStringLength,
        TensorNameLength,
        TensorNDims,
        TensorDim,
        TensorType,
        TensorOffset,
    };

    enum class ArrayHeaderContext : uint8_t {
        MetadataValue,
        ArrayElement,
    };

    struct FixedReader {
        std::array<uint8_t, 8> bytes{};
        uint8_t have = 0;
        uint8_t width = 0;

        void begin(uint8_t width_) noexcept {
            width = width_;
            have = 0;
        }

        bool take(std::span<const std::byte>& source, uint64_t& value) noexcept {
            while (have < width && !source.empty()) {
                bytes[have++] = static_cast<uint8_t>(source.front());
                source = source.subspan(1);
            }
            if (have < width) {
                return false;
            }
            value = 0;
            for (uint8_t i = 0; i < width; ++i) {
                value |= static_cast<uint64_t>(bytes[i]) << (8 * i);
            }
            have = 0;
            return true;
        }
    };

    struct Utf8Decoder {
        uint8_t need = 0;
        uint32_t codepoint = 0;
        uint32_t minimum = 0;

        void reset() noexcept { *this = Utf8Decoder{}; }
        bool finished() const noexcept { return need == 0; }

        bool feed(std::span<const char> data) noexcept {
            for (char raw : data) {
                const auto byte = static_cast<uint8_t>(raw);
                if (need == 0) {
                    if (byte < 0x80) {
                        continue;
                    }
                    if (byte >= 0xC2 && byte <= 0xDF) {
                        need = 1;
                        codepoint = byte & 0x1Fu;
                        minimum = 0x80;
                    } else if (byte >= 0xE0 && byte <= 0xEF) {
                        need = 2;
                        codepoint = byte & 0x0Fu;
                        minimum = byte == 0xE0 ? 0xA000u : 0x800u;
                    } else if (byte >= 0xF0 && byte <= 0xF4) {
                        need = 3;
                        codepoint = byte & 0x07u;
                        minimum = byte == 0xF0 ? 0x10000u : 0x1000u;
                    } else {
                        return false;
                    }
                } else {
                    if (byte < 0x80 || byte > 0xBF) {
                        return false;
                    }
                    codepoint = (codepoint << 6) | (byte & 0x3Fu);
                    --need;
                    if (need == 0) {
                        if (codepoint < minimum || codepoint > 0x10FFFFu ||
                            (codepoint >= 0xD800u && codepoint <= 0xDFFFu)) {
                            return false;
                        }
                    }
                }
            }
            return true;
        }
    };

    struct KeyMatcher {
        static constexpr std::array<char, 17> target = {
            'g', 'e', 'n', 'e', 'r', 'a', 'l', '.', 'a', 'l', 'i', 'g', 'n', 'm', 'e', 'n', 't'};
        size_t position = 0;

        void reset() noexcept { position = 0; }
        void feed(std::span<const char> data) noexcept {
            for (char c : data) {
                if (position < target.size() && c == target[position]) {
                    ++position;
                } else {
                    position = target.size() + 1;
                }
            }
        }
        bool matches() const noexcept { return position == target.size(); }
    };

    struct ArrayFrame {
        ValueType element_type = ValueType::UInt8;
        uint32_t depth = 0;
        uint64_t length = 0;
        uint64_t remaining = 0;
        uint64_t current_index = 0;
    };

    void validate_config();
    void fail(ErrorCode code, const char* message, uint64_t offset) noexcept;
    bool add_offset(uint64_t bytes) noexcept;
    void begin_field(Field field, uint8_t width) noexcept;
    void step(std::span<const std::byte>& cursor);
    void handle_fixed(uint64_t value);
    void handle_magic(uint64_t value);
    void handle_version(uint64_t value);
    void handle_tensor_count(uint64_t value);
    void handle_metadata_count(uint64_t value);
    void handle_key_length(uint64_t value);
    void handle_metadata_value_type(uint64_t value);
    void handle_metadata_scalar(uint64_t value);
    void handle_array_type(uint64_t value);
    void handle_array_length(uint64_t value);
    void handle_array_scalar(uint64_t value);
    void handle_tensor_name_length(uint64_t value);
    void handle_tensor_ndims(uint64_t value);
    void handle_tensor_dim(uint64_t value);
    void handle_tensor_type(uint64_t value);
    void handle_tensor_offset(uint64_t value);

    void start_string(StringSlot slot, uint64_t owner, uint64_t length);
    void read_string(std::span<const std::byte>& cursor);
    void emit_string_block(size_t length, bool last);
    void finish_string();

    void start_next_array_element();
    void finish_array_element();
    void close_array();
    void finish_metadata_value();
    void begin_next_metadata_key();
    void begin_tensor_table();
    void begin_next_tensor_name();
    void enter_header_padding();

    void start_padding(PaddingLocation location, uint64_t tensor_index,
                      uint64_t data_relative_offset, uint64_t length);
    void read_padding(std::span<const std::byte>& cursor);
    void complete_padding();

    void enter_tensor_payload(uint64_t index);
    void read_payload(std::span<const std::byte>& cursor);
    void emit_payload_block(size_t length);
    void complete_tensor_payload();
    void complete_stream();

    static uint64_t fnv1a64_byte(uint64_t hash, uint8_t byte) noexcept;
    static uint64_t align_up(uint64_t value, uint32_t alignment, bool& overflow) noexcept;
    static uint8_t scalar_width(ValueType type) noexcept;
    static bool valid_value_type(uint32_t type) noexcept;
    std::span<const uint64_t> current_path() const noexcept;

    Config config_;
    EventHandler& handler_;
    TensorLayoutSource* layout_;
    ParseError error_;

    Phase phase_ = Phase::ReadFixed;
    Field field_ = Field::Magic;
    uint64_t field_start_offset_ = 0;
    FixedReader fixed_;
    uint64_t stream_offset_ = 0;

    uint32_t version_ = 0;
    uint64_t metadata_total_ = 0;
    uint64_t metadata_done_ = 0;
    uint64_t tensor_total_ = 0;
    uint64_t tensor_done_ = 0;
    uint32_t alignment_ = kDefaultAlignment;
    bool pending_alignment_key_ = false;
    ValueType current_scalar_type_ = ValueType::UInt8;

    StringSlot string_slot_ = StringSlot::MetadataKey;
    uint64_t string_owner_ = 0;
    uint64_t string_declared_ = 0;
    uint64_t string_remaining_ = 0;
    uint64_t string_chunk_index_ = 0;
    uint16_t string_block_len_ = 0;
    std::array<char, kStringBlockBytes> string_block_{};
    Utf8Decoder utf8_;
    KeyMatcher key_matcher_;

    ArrayHeaderContext array_header_context_ = ArrayHeaderContext::MetadataValue;
    ValueType pending_array_type_ = ValueType::UInt8;
    std::array<ArrayFrame, kHardMaxArrayDepth> array_stack_{};
    uint8_t array_depth_ = 0;
    std::array<uint64_t, kHardMaxArrayDepth> path_{};

    uint32_t tensor_ndims_ = 0;
    uint32_t tensor_dims_read_ = 0;
    std::array<uint64_t, kHardMaxTensorDims> tensor_dims_{};
    uint32_t tensor_type_ = 0;
    uint64_t tensor_offset_ = 0;
    uint64_t tensor_bytes_ = 0;
    bool tensor_size_known_ = false;
    uint64_t previous_tensor_offset_ = 0;
    uint64_t previous_tensor_bytes_ = 0;
    bool previous_tensor_size_known_ = false;
    bool have_previous_tensor_ = false;

    PaddingLocation padding_location_ = PaddingLocation::Header;
    uint64_t padding_tensor_index_ = UINT64_MAX;
    uint64_t padding_start_offset_ = 0;
    uint64_t padding_data_cursor_ = 0;
    uint64_t padding_length_total_ = 0;
    uint64_t padding_remaining_ = 0;
    uint64_t padding_hash_ = 0xcbf29ce484222325ULL;
    bool padding_all_zero_ = true;
    uint64_t total_padding_bytes_ = 0;

    bool opaque_payload_ = false;
    uint64_t current_tensor_index_ = UINT64_MAX;
    uint64_t current_payload_total_ = 0;
    uint64_t payload_remaining_ = 0;
    uint64_t payload_block_len_ = 0;
    uint64_t payload_block_index_ = 0;
    uint64_t payload_hash_ = 0xcbf29ce484222325ULL;
    std::array<std::byte, kPayloadBlockBytes> payload_block_{};
    uint64_t total_payload_bytes_ = 0;
};

static_assert(sizeof(Parser) <= 64 * 1024, "parser working state must stay within 64 KiB");

}  // namespace gguf_stream
