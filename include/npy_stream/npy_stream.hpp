#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace npy_stream {

// The decoder never copies the complete NPY header.  These are the only
// fixed-size grammar/dtype string buffers used while parsing the dictionary.
inline constexpr std::size_t kMaxKeyLength = 64;
inline constexpr std::size_t kMaxDtypeLength = 128;

// Shape dimensions are stored in a fixed array so valid frames can be decoded
// without any heap allocation.  A larger tuple is rejected before payload.
inline constexpr std::size_t kMaxDimensions = 256;

// Payload slices are coalesced into this fixed staging area.  Complete slices
// that arrive contiguously in the caller's input bypass the staging area.
inline constexpr std::size_t kSliceScratchBytes = 32 * 1024;
static_assert(kSliceScratchBytes <= 32 * 1024,
              "the internal payload scratch limit is 32 KiB");

enum class Error : std::uint8_t {
    none = 0,
    bad_magic,
    unsupported_version,
    bad_header_length,
    header_syntax,
    key_too_long,
    dtype_too_long,
    duplicate_key,
    unknown_key,
    missing_field,
    unsupported_dtype,
    fortran_order_unsupported,
    shape_overflow,
    payload_size_overflow,
    header_length_mismatch,
    too_many_dimensions,
    slice_size_unsupported,
    sink_aborted,
    invalid_argument,
    incomplete_stream,
};

using ErrorCode = Error;
using Status = Error;

enum class ByteOrder : std::uint8_t {
    little = '<',
    big = '>',
    native = '=',
    not_applicable = '|',
};

const char* error_message(Error error) noexcept;

struct FrameView {
    std::uint64_t frame_index = 0;
    std::uint64_t header_bytes = 0;
    std::uint64_t payload_bytes = 0;
    std::uint64_t element_count = 0;
    std::uint64_t rows = 0;
    std::uint64_t row_bytes = 0;
    std::uint64_t rows_per_slice = 0;
    std::uint64_t itemsize = 0;
    std::uint32_t ndim = 0;
    std::uint8_t version = 0;
    ByteOrder byte_order = ByteOrder::native;
    char dtype_kind = '\0';
    bool fortran_order = false;
    const std::uint64_t* shape_data = nullptr;
    const char* dtype_text = nullptr;
    std::uint16_t dtype_length = 0;

    std::span<const std::uint64_t> shape() const noexcept {
        return std::span<const std::uint64_t>(shape_data,
                                             static_cast<std::size_t>(ndim));
    }

    std::string_view dtype() const noexcept {
        if (dtype_text == nullptr) {
            return {};
        }
        return std::string_view(dtype_text, dtype_length);
    }
};

struct SliceView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    // Row coordinates use the first axis as the row axis.  For a rank-1 array
    // one row is one element; for a rank-0 array the scalar is one row.
    std::uint64_t row_begin = 0;
    std::uint64_t row_count = 0;
    std::uint64_t byte_offset = 0;
    bool final_slice = false;

    std::span<const std::uint8_t> bytes() const noexcept {
        return std::span<const std::uint8_t>(data, size);
    }
};

struct Callbacks {
    void* context = nullptr;

    // Called once after a header has passed all validation, immediately before
    // the first payload byte is consumed.  Return false to abort the stream.
    bool (*on_frame_begin)(void*, const FrameView&) noexcept = nullptr;

    // Called for each complete caller-configured row slice.  The view is valid
    // only for the duration of the call.  Return false to abort the stream.
    bool (*on_slice)(void*, const FrameView&, const SliceView&) noexcept = nullptr;

    // Called after the last payload byte and before parsing the next frame.
    bool (*on_frame_end)(void*, const FrameView&) noexcept = nullptr;
};

class Decoder final {
public:
    Decoder() noexcept = default;
    explicit Decoder(std::uint64_t rows_per_slice) noexcept;
    Decoder(Callbacks callbacks, std::uint64_t rows_per_slice = 1) noexcept;

    void set_callbacks(Callbacks callbacks) noexcept;
    Callbacks callbacks() const noexcept;

    // May only be changed before the first byte of a frame.  0 is normalized to
    // 1.  A slice whose bytes exceed the fixed scratch area is rejected at the
    // end of header parsing, before any payload is consumed.
    bool set_rows_per_slice(std::uint64_t rows_per_slice) noexcept;
    std::uint64_t rows_per_slice() const noexcept;

    // Optional host-owned staging for row slices larger than 32 KiB.  Pass
    // {nullptr, 0} to return to the internal fixed scratch area.  The decoder
    // never allocates this storage and never frees it.  May be changed only at
    // a frame boundary.
    bool set_slice_storage(std::uint8_t* storage, std::size_t capacity) noexcept;
    std::size_t slice_storage_capacity() const noexcept;

    // Consumes any prefix of a concatenated NPY v1/v2/v3 byte stream.  Input
    // may be split at every byte.  Returns false if a fatal error occurred.
    bool feed(std::span<const std::uint8_t> input) noexcept;
    bool feed(std::span<const std::byte> input) noexcept;
    bool feed(const std::uint8_t* data, std::size_t size) noexcept;

    // True only when the input ends exactly on a frame boundary.
    bool finish() noexcept;

    Error error() const noexcept;
    bool ok() const noexcept;
    bool at_frame_boundary() const noexcept;

    std::uint64_t frames_completed() const noexcept;
    std::uint64_t bytes_consumed() const noexcept;
    std::uint64_t scratch_bytes_used() const noexcept;

    // Valid only while a frame is active.
    const FrameView* current_frame() const noexcept;

    void reset() noexcept;

    static constexpr std::size_t scratch_capacity() noexcept {
        return kSliceScratchBytes;
    }
    static constexpr std::size_t max_dimensions() noexcept {
        return kMaxDimensions;
    }

private:
    enum class Phase : std::uint8_t {
        magic,
        version,
        header_length,
        header,
        payload,
    };

    enum class HeaderState : std::uint8_t {
        begin,
        entry_or_end,
        key_body,
        key_escape,
        after_key,
        descr_start,
        descr_body,
        descr_escape,
        fortran_start,
        fortran_word,
        shape_start,
        shape_after_open,
        shape_digits,
        shape_after_digit,
        shape_after_comma,
        after_value,
        after_entry,
        after_dict,
    };

    bool fail(Error error) noexcept;
    void reset_frame_parser() noexcept;
    void reset_stream() noexcept;
    void consume_magic(std::uint8_t byte) noexcept;
    void consume_version(std::uint8_t byte) noexcept;
    void consume_header_length(std::uint8_t byte) noexcept;
    void consume_header_byte(std::uint8_t byte) noexcept;
    void parse_header_byte(std::uint8_t byte) noexcept;
    void finalize_header() noexcept;
    void begin_key(std::uint8_t quote) noexcept;
    void append_key(std::uint8_t byte) noexcept;
    void append_dtype(std::uint8_t byte) noexcept;
    void finish_key() noexcept;
    void begin_value() noexcept;
    void finish_fortran_word() noexcept;
    void finish_shape_dimension() noexcept;
    void compute_layout() noexcept;
    void begin_payload() noexcept;
    void process_payload(const std::uint8_t*& data, std::size_t& size) noexcept;
    void emit_slice(const std::uint8_t* data, std::size_t size,
                    std::uint64_t row_count) noexcept;
    void finish_frame() noexcept;

    Phase phase_ = Phase::magic;
    HeaderState header_state_ = HeaderState::begin;
    Error error_ = Error::none;
    Callbacks callbacks_{};

    std::uint64_t rows_per_slice_ = 1;
    std::uint64_t bytes_consumed_ = 0;
    std::uint64_t frames_completed_ = 0;
    std::uint64_t scratch_bytes_used_ = 0;
    std::uint8_t* external_slice_storage_ = nullptr;
    std::size_t slice_storage_capacity_ = kSliceScratchBytes;

    std::uint8_t magic_index_ = 0;
    std::uint8_t version_ = 0;
    std::uint8_t length_bytes_needed_ = 0;
    std::uint8_t length_bytes_read_ = 0;
    std::array<std::uint8_t, 4> length_buffer_{};
    std::uint64_t header_length_ = 0;
    std::uint64_t header_remaining_ = 0;

    std::array<char, kMaxKeyLength> key_{};
    std::size_t key_length_ = 0;
    std::array<char, kMaxDtypeLength> dtype_{};
    std::size_t dtype_length_ = 0;
    std::array<char, 16> fortran_word_{};
    std::uint8_t fortran_word_length_ = 0;
    std::uint8_t quote_ = 0;

    std::array<std::uint64_t, kMaxDimensions> shape_{};
    std::uint32_t ndim_ = 0;
    std::uint64_t shape_dim_ = 0;
    bool shape_had_comma_ = false;

    bool key_seen_ = false;
    bool descr_seen_ = false;
    bool fortran_seen_ = false;
    bool shape_seen_ = false;
    bool has_descr_ = false;
    bool has_fortran_ = false;
    bool has_shape_ = false;
    bool fortran_order_ = false;

    FrameView frame_{};
    bool frame_active_ = false;
    std::uint64_t payload_remaining_ = 0;
    std::uint64_t payload_emitted_ = 0;
    std::uint64_t rows_remaining_ = 0;
    std::uint64_t rows_emitted_ = 0;
    std::uint64_t pending_rows_ = 0;
    std::uint64_t pending_target_ = 0;
    std::uint64_t pending_fill_ = 0;
    std::array<std::uint8_t, kSliceScratchBytes> scratch_{};

    std::uint8_t* slice_storage() noexcept {
        return external_slice_storage_ != nullptr ? external_slice_storage_
                                                  : scratch_.data();
    }
};

// Familiar spellings for hosts that prefer an explicit stream name.
using StreamDecoder = Decoder;
using NpyStreamDecoder = Decoder;
using StreamingDecoder = Decoder;
using NpyDecoder = Decoder;
using Parser = Decoder;
using NpyFrame = FrameView;
using NpySlice = SliceView;

}  // namespace npy_stream

namespace npy {
using npy_stream::ByteOrder;
using npy_stream::Callbacks;
using npy_stream::Decoder;
using npy_stream::Error;
using npy_stream::ErrorCode;
using npy_stream::FrameView;
using npy_stream::NpyDecoder;
using npy_stream::NpyFrame;
using npy_stream::NpySlice;
using npy_stream::NpyStreamDecoder;
using npy_stream::SliceView;
using npy_stream::Status;
using npy_stream::StreamDecoder;
using npy_stream::StreamingDecoder;
using npy_stream::error_message;
}  // namespace npy
