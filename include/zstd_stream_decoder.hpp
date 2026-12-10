#ifndef ZSTD_STREAM_DECODER_HPP
#define ZSTD_STREAM_DECODER_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <variant>

namespace zstd_stream {

namespace detail {
class CompressedBlockSizeAnalyzer;
}

inline constexpr std::uint32_t kFrameMagic = 0xFD2FB528u;
inline constexpr std::uint32_t kSkippableMagicBase = 0x184D2A50u;
inline constexpr std::uint32_t kSkippableMagicMask = 0xFFFFFFF0u;
inline constexpr std::size_t kMaximumBlockSize = 128u * 1024u;
inline constexpr std::size_t kChecksumSize = 4u;

enum class BlockType : std::uint8_t {
    raw = 0,
    rle = 1,
    compressed = 2,
    reserved = 3,
};

enum class ErrorCode : std::uint8_t {
    none = 0,
    bad_magic,
    truncated_input,
    reserved_frame_header_bits,
    invalid_frame_header,
    reserved_block_type,
    block_too_large,
    block_exceeds_window,
    decoded_size_overflow,
    content_size_mismatch,
    malformed_compressed_block,
};

enum class DecompressedSizePolicy : std::uint8_t {
    // Validate raw and RLE blocks.  Compressed blocks are reported but their
    // decompressed size is treated as unknown unless an oracle is supplied.
    structural,
    // Require a decompressed-size oracle for every compressed block when the
    // frame declares a content size.  The parser still never decodes literals
    // itself.
    strict,
};

struct ErrorInfo {
    ErrorCode code = ErrorCode::none;
    std::uint64_t offset = 0; // first byte that made the stream invalid
    const char* message = "";
};

struct FrameHeaderInfo {
    std::uint64_t frame_offset = 0;
    std::uint64_t descriptor_offset = 0;
    std::uint64_t header_end = 0;
    std::uint32_t header_size = 0; // includes the 4-byte magic
    std::uint8_t descriptor = 0;
    bool single_segment = false;
    bool content_checksum = false;
    bool has_content_size = false;
    std::uint64_t content_size = 0;
    std::uint64_t window_limit = 0;
    std::uint32_t dictionary_id = 0;
    std::uint8_t dictionary_id_size = 0;
    std::uint8_t content_size_field_size = 0;
};

struct SkippableFrameInfo {
    std::uint64_t frame_offset = 0;
    std::uint64_t header_end = 0;
    std::uint64_t payload_offset = 0;
    std::uint64_t payload_size = 0;
    std::uint32_t magic = 0;
};

struct BlockHeaderInfo {
    std::uint64_t frame_offset = 0;
    std::uint64_t header_offset = 0;
    std::uint64_t payload_offset = 0;
    std::uint64_t payload_size = 0;
    std::uint32_t block_index = 0;
    std::uint32_t block_size = 0;
    BlockType type = BlockType::raw;
    bool last_block = false;
    bool has_decoded_size = false;
    std::uint64_t decoded_size = 0;
};

struct PayloadSlice {
    std::uint64_t frame_offset = 0;
    std::uint64_t offset = 0;
    std::uint64_t payload_offset = 0;
    std::uint64_t block_offset = 0;
    std::uint64_t payload_size = 0;
    std::uint32_t block_index = 0;
    BlockType type = BlockType::raw;
    std::span<const std::uint8_t> data;
    bool final_slice = false;
};

struct ChecksumInfo {
    std::uint64_t frame_offset = 0;
    std::uint64_t offset = 0;
    std::uint32_t size = kChecksumSize;
};

struct FrameEndInfo {
    std::uint64_t frame_offset = 0;
    std::uint64_t end_offset = 0;
    std::uint64_t decoded_size = 0;
    bool decoded_size_known = true;
    bool had_checksum = false;
};

using Event = std::variant<FrameHeaderInfo, SkippableFrameInfo, BlockHeaderInfo,
                           PayloadSlice, ChecksumInfo, FrameEndInfo, ErrorInfo>;

// Called synchronously while feed() is running.  A PayloadSlice span points
// into the caller's input buffer and is valid only for the duration of the
// callback.  No payload bytes are retained by the decoder.
using EventSink = std::function<void(const Event&)>;

struct DecoderOptions {
    bool emit_payload_slices = true;
    DecompressedSizePolicy decompressed_size_policy =
        DecompressedSizePolicy::structural;

    // Optional hook used to obtain the decompressed size of a compressed
    // block.  The parser delivers it the exact compressed payload bytes as a
    // contiguous span after the block has been received.  Return nullopt when
    // the payload cannot be analyzed.  In strict mode nullopt is an error.
    using CompressedSizeOracle =
        std::function<std::optional<std::uint64_t>(std::span<const std::uint8_t>)>;
    CompressedSizeOracle compressed_size_oracle;

    // Retain at most one compressed block (<= 128 KiB) so that the oracle can
    // see contiguous bytes.  Disable this only when no oracle is needed.
    bool buffer_compressed_payload_for_oracle = true;

    // Use the built-in size-only compressed-block analyzer.  It reads FSE
    // sequence tables and bitstreams to obtain the regenerated size without
    // decompressing literals, so strict content-size checks work without an
    // external compression library.
    bool use_builtin_compressed_size_analyzer = true;
};

class StreamDecoder {
public:
    explicit StreamDecoder(EventSink sink = {}, DecoderOptions options = {});
    ~StreamDecoder();

    StreamDecoder(const StreamDecoder&) = delete;
    StreamDecoder& operator=(const StreamDecoder&) = delete;
    StreamDecoder(StreamDecoder&&) = delete;
    StreamDecoder& operator=(StreamDecoder&&) = delete;

    // Feed may be called with any split, including one byte at a time.
    // Returns the number of bytes consumed.  On a malformed stream this is
    // the position just after the first offending byte and no further bytes
    // are consumed.
    std::size_t feed(std::span<const std::uint8_t> input);
    std::size_t feed(const std::uint8_t* data, std::size_t size) {
        return feed(std::span<const std::uint8_t>(data, size));
    }

    // Signals end of stream.  A stream ending in the middle of a frame
    // header, block header, payload, skippable payload, or checksum produces
    // a truncated_input error at the current absolute offset.
    bool finish();

    // Resets parser state and event/error bookkeeping.  The sink and options
    // are preserved.
    void reset();

    bool ok() const noexcept { return error_.code == ErrorCode::none; }
    bool failed() const noexcept { return !ok(); }
    const ErrorInfo& error() const noexcept { return error_; }

    std::uint64_t offset() const noexcept { return offset_; }
    std::uint64_t frame_offset() const noexcept { return magic_start_; }
    std::uint64_t decoded_size() const noexcept { return decoded_total_; }
    std::uint64_t frames_completed() const noexcept { return frames_completed_; }

private:
    enum class State : std::uint8_t {
        magic,
        frame_descriptor,
        window_descriptor,
        dictionary_id,
        content_size,
        block_header_0,
        block_header_1,
        block_header_2,
        block_payload,
        checksum,
        skippable_size,
        skippable_payload,
        failed,
    };

    void emit(const Event& event);
    void raise(ErrorCode code, std::uint64_t offset, const char* message);
    void enter_magic() noexcept;
    void process_magic_byte(std::uint8_t byte);
    void process_frame_descriptor(std::uint8_t descriptor);
    void process_window_descriptor(std::uint8_t descriptor);
    void process_dictionary_byte(std::uint8_t byte);
    void process_content_size_byte(std::uint8_t byte);
    void complete_frame_header();
    void process_block_header_byte(std::uint8_t byte);
    void complete_block_header();
    std::size_t process_payload(std::span<const std::uint8_t> input);
    void complete_block_payload();
    std::size_t process_checksum(std::span<const std::uint8_t> input);
    void process_skippable_size_byte(std::uint8_t byte);
    std::size_t process_skippable_payload(std::span<const std::uint8_t> input);
    void complete_frame();
    void consume_compressed_payload(std::span<const std::uint8_t> data);
    bool evaluate_compressed_size();
    bool account_decoded(std::uint64_t amount, std::uint64_t error_offset);
    bool check_content_at_frame_end();

    EventSink sink_;
    DecoderOptions options_;
    State state_ = State::magic;
    ErrorInfo error_{};
    std::uint64_t offset_ = 0;
    std::uint64_t frames_completed_ = 0;

    // Current frame header values.
    std::uint64_t magic_start_ = 0;
    std::uint32_t magic_value_ = 0;
    bool skippable_frame_ = false;
    std::uint8_t magic_bytes_[4] = {};
    std::uint8_t magic_seen_ = 0;
    std::uint64_t descriptor_offset_ = 0;
    std::uint8_t descriptor_ = 0;
    bool single_segment_ = false;
    bool content_checksum_ = false;
    bool has_content_size_ = false;
    std::uint64_t content_size_ = 0;
    std::uint64_t window_limit_ = 0;
    std::uint32_t dictionary_id_ = 0;
    std::uint8_t dictionary_id_size_ = 0;
    std::uint8_t content_size_field_size_ = 0;
    std::uint8_t dictionary_seen_ = 0;
    std::uint8_t content_size_seen_ = 0;
    std::uint32_t header_size_ = 0;

    // Current block values.
    std::uint64_t block_header_offset_ = 0;
    std::uint64_t block_payload_offset_ = 0;
    std::uint8_t block_header_bytes_[3] = {};
    std::uint32_t block_index_ = 0;
    std::uint32_t block_size_ = 0;
    BlockType block_type_ = BlockType::raw;
    bool last_block_ = false;
    bool block_decoded_size_known_ = false;
    std::uint64_t block_decoded_size_ = 0;
    std::uint64_t payload_remaining_ = 0;
    std::uint64_t payload_size_ = 0;
    std::uint64_t payload_consumed_ = 0;
    std::uint64_t decoded_total_ = 0;
    bool decoded_total_known_ = true;
    std::uint64_t checksum_remaining_ = 0;

    // Compressed-block oracle staging.  This is capped at kMaximumBlockSize.
    bool compressed_buffering_ = false;
    bool compressed_payload_complete_ = false;
    std::size_t compressed_buffer_size_ = 0;
    std::uint8_t compressed_buffer_[kMaximumBlockSize] = {};

    // Skippable-frame values.
    std::uint64_t skippable_payload_offset_ = 0;
    std::uint64_t skippable_payload_size_ = 0;
    std::uint64_t skippable_payload_remaining_ = 0;
    std::uint8_t skippable_size_bytes_[4] = {};
    std::uint8_t skippable_size_seen_ = 0;

    std::unique_ptr<detail::CompressedBlockSizeAnalyzer> compressed_size_analyzer_;
};

// Convenience whole-buffer entry point for tests and small archives.  It
// still parses incrementally internally and never copies payloads.
inline bool scan(std::span<const std::uint8_t> input, EventSink sink,
                 DecoderOptions options = {}) {
    StreamDecoder decoder(std::move(sink), std::move(options));
    return decoder.feed(input) == input.size() && decoder.finish();
}

} // namespace zstd_stream

#endif
