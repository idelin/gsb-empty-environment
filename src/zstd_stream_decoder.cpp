#include "zstd_stream_decoder.hpp"
#include "zstd_block_size_analyzer.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

namespace zstd_stream {
namespace {

constexpr std::uint8_t kStandardMagicBytes[4] = {0x28, 0xB5, 0x2F, 0xFD};
constexpr std::uint8_t kSkippableMagicPrefix[3] = {0x50, 0x2A, 0x4D};

std::uint32_t read_le32(const std::uint8_t bytes[4]) noexcept {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

std::uint64_t read_le_part(std::uint64_t value, std::uint8_t byte,
                           std::uint8_t index) noexcept {
    return value | (static_cast<std::uint64_t>(byte) << (index * 8u));
}

constexpr const char* kMessageBadMagic = "invalid zstd or skippable-frame magic";
constexpr const char* kMessageTruncated = "stream ended inside a frame";
constexpr const char* kMessageReservedHeader =
    "reserved frame-header descriptor bits are non-zero";
constexpr const char* kMessageInvalidHeader = "invalid frame header";
constexpr const char* kMessageReservedBlock = "reserved block type";
constexpr const char* kMessageBlockTooLarge =
    "block size exceeds the 128 KiB maximum";
constexpr const char* kMessageDecodedOverflow = "decoded size overflows uint64";
constexpr const char* kMessageContentMismatch =
    "decoded payload total does not match declared content size";
constexpr const char* kMessageCompressed =
    "compressed block cannot be size-validated";

} // namespace

StreamDecoder::StreamDecoder(EventSink sink, DecoderOptions options)
    : sink_(std::move(sink)), options_(std::move(options)) {
    if (options_.use_builtin_compressed_size_analyzer) {
        compressed_size_analyzer_ =
            std::make_unique<detail::CompressedBlockSizeAnalyzer>();
    }
    reset();
}

StreamDecoder::~StreamDecoder() = default;

void StreamDecoder::reset() {
    state_ = State::magic;
    error_ = {};
    offset_ = 0;
    frames_completed_ = 0;

    magic_start_ = 0;
    magic_value_ = 0;
    skippable_frame_ = false;
    std::memset(magic_bytes_, 0, sizeof(magic_bytes_));
    magic_seen_ = 0;
    descriptor_offset_ = 0;
    descriptor_ = 0;
    single_segment_ = false;
    content_checksum_ = false;
    has_content_size_ = false;
    content_size_ = 0;
    window_limit_ = 0;
    dictionary_id_ = 0;
    dictionary_id_size_ = 0;
    content_size_field_size_ = 0;
    dictionary_seen_ = 0;
    content_size_seen_ = 0;
    header_size_ = 0;

    block_header_offset_ = 0;
    block_payload_offset_ = 0;
    std::memset(block_header_bytes_, 0, sizeof(block_header_bytes_));
    block_index_ = 0;
    block_size_ = 0;
    block_type_ = BlockType::raw;
    last_block_ = false;
    block_decoded_size_known_ = false;
    block_decoded_size_ = 0;
    payload_remaining_ = 0;
    payload_size_ = 0;
    payload_consumed_ = 0;
    decoded_total_ = 0;
    decoded_total_known_ = true;
    checksum_remaining_ = 0;

    compressed_buffering_ = false;
    compressed_payload_complete_ = false;
    compressed_buffer_size_ = 0;

    skippable_payload_offset_ = 0;
    skippable_payload_size_ = 0;
    skippable_payload_remaining_ = 0;
    std::memset(skippable_size_bytes_, 0, sizeof(skippable_size_bytes_));
    skippable_size_seen_ = 0;

    if (compressed_size_analyzer_) {
        compressed_size_analyzer_->reset();
    }
}

void StreamDecoder::emit(const Event& event) {
    if (sink_) {
        sink_(event);
    }
}

void StreamDecoder::raise(ErrorCode code, std::uint64_t offset,
                          const char* message) {
    if (error_.code != ErrorCode::none) {
        return;
    }
    error_ = ErrorInfo{code, offset, message};
    state_ = State::failed;
    emit(Event{error_});
}

void StreamDecoder::enter_magic() noexcept {
    state_ = State::magic;
    magic_seen_ = 0;
    skippable_frame_ = false;
    magic_value_ = 0;
}

std::size_t StreamDecoder::feed(std::span<const std::uint8_t> input) {
    if (state_ == State::failed) {
        return 0;
    }

    std::size_t pos = 0;
    while (pos < input.size() && state_ != State::failed) {
        switch (state_) {
        case State::magic:
            process_magic_byte(input[pos]);
            ++pos;
            break;
        case State::frame_descriptor:
            process_frame_descriptor(input[pos]);
            ++pos;
            break;
        case State::window_descriptor:
            process_window_descriptor(input[pos]);
            ++pos;
            break;
        case State::dictionary_id:
            process_dictionary_byte(input[pos]);
            ++pos;
            break;
        case State::content_size:
            process_content_size_byte(input[pos]);
            ++pos;
            break;
        case State::block_header_0:
        case State::block_header_1:
        case State::block_header_2:
            process_block_header_byte(input[pos]);
            ++pos;
            break;
        case State::block_payload:
            pos += process_payload(input.subspan(pos));
            break;
        case State::checksum:
            pos += process_checksum(input.subspan(pos));
            break;
        case State::skippable_size:
            process_skippable_size_byte(input[pos]);
            ++pos;
            break;
        case State::skippable_payload:
            pos += process_skippable_payload(input.subspan(pos));
            break;
        case State::failed:
            break;
        }
    }
    return pos;
}

bool StreamDecoder::finish() {
    if (state_ == State::failed) {
        return false;
    }
    if (state_ == State::magic && magic_seen_ == 0) {
        return true;
    }
    raise(ErrorCode::truncated_input, offset_, kMessageTruncated);
    return false;
}

void StreamDecoder::process_magic_byte(std::uint8_t byte) {
    if (magic_seen_ == 0) {
        magic_start_ = offset_;
    }

    const std::uint64_t byte_offset = offset_;
    magic_bytes_[magic_seen_] = byte;
    ++offset_;

    switch (magic_seen_) {
    case 0:
        if (byte != kStandardMagicBytes[0] &&
            (byte & 0xF0u) != kSkippableMagicPrefix[0]) {
            raise(ErrorCode::bad_magic, byte_offset, kMessageBadMagic);
            return;
        }
        break;
    case 1:
        if (magic_bytes_[0] == kStandardMagicBytes[0]) {
            if (byte != kStandardMagicBytes[1]) {
                raise(ErrorCode::bad_magic, byte_offset, kMessageBadMagic);
                return;
            }
        } else if (byte != kSkippableMagicPrefix[1]) {
            raise(ErrorCode::bad_magic, byte_offset, kMessageBadMagic);
            return;
        }
        break;
    case 2:
        if (magic_bytes_[0] == kStandardMagicBytes[0]) {
            if (byte != kStandardMagicBytes[2]) {
                raise(ErrorCode::bad_magic, byte_offset, kMessageBadMagic);
                return;
            }
        } else if (byte != kSkippableMagicPrefix[2]) {
            raise(ErrorCode::bad_magic, byte_offset, kMessageBadMagic);
            return;
        }
        break;
    case 3:
        if (magic_bytes_[0] == kStandardMagicBytes[0]) {
            if (byte != kStandardMagicBytes[3]) {
                raise(ErrorCode::bad_magic, byte_offset, kMessageBadMagic);
                return;
            }
        } else if (byte != 0x18u ||
                   (magic_bytes_[0] & 0xF0u) != 0x50u) {
            raise(ErrorCode::bad_magic, byte_offset, kMessageBadMagic);
            return;
        }

        magic_value_ = read_le32(magic_bytes_);
        if ((magic_value_ & kSkippableMagicMask) == kSkippableMagicBase) {
            skippable_frame_ = true;
            decoded_total_ = 0;
            decoded_total_known_ = true;
            state_ = State::skippable_size;
            skippable_size_seen_ = 0;
        } else {
            skippable_frame_ = false;
            if (compressed_size_analyzer_) {
                compressed_size_analyzer_->reset();
            }
            state_ = State::frame_descriptor;
        }
        magic_seen_ = 0;
        return;
    default:
        break;
    }
    ++magic_seen_;
}

void StreamDecoder::process_frame_descriptor(std::uint8_t descriptor) {
    descriptor_offset_ = offset_;
    descriptor_ = descriptor;
    ++offset_;

    if ((descriptor & 0x18u) != 0) {
        raise(ErrorCode::reserved_frame_header_bits, descriptor_offset_,
              kMessageReservedHeader);
        return;
    }

    const std::uint8_t fcs_flag =
        static_cast<std::uint8_t>((descriptor >> 6) & 3u);
    const std::uint8_t single =
        static_cast<std::uint8_t>((descriptor >> 5) & 1u);
    const std::uint8_t checksum =
        static_cast<std::uint8_t>((descriptor >> 2) & 1u);
    const std::uint8_t dict_flag = static_cast<std::uint8_t>(descriptor & 3u);

    single_segment_ = single != 0;
    content_checksum_ = checksum != 0;
    dictionary_id_size_ = (dict_flag == 0)   ? 0
                          : (dict_flag == 1) ? 1
                          : (dict_flag == 2) ? 2
                                             : 4;

    switch (fcs_flag) {
    case 0:
        content_size_field_size_ = single_segment_ ? 1 : 0;
        break;
    case 1:
        content_size_field_size_ = 2;
        break;
    case 2:
        content_size_field_size_ = 4;
        break;
    case 3:
        content_size_field_size_ = 8;
        break;
    }

    has_content_size_ = content_size_field_size_ != 0;
    content_size_ = 0;
    content_size_seen_ = 0;
    dictionary_id_ = 0;
    dictionary_seen_ = 0;
    window_limit_ = 0;
    header_size_ = 4 + 1;

    if (!single_segment_) {
        state_ = State::window_descriptor;
    } else if (dictionary_id_size_ != 0) {
        state_ = State::dictionary_id;
    } else if (has_content_size_) {
        state_ = State::content_size;
    } else {
        complete_frame_header();
    }
}

void StreamDecoder::process_window_descriptor(std::uint8_t descriptor) {
    ++offset_;
    ++header_size_;

    const std::uint8_t exponent = static_cast<std::uint8_t>(descriptor >> 3);
    const std::uint8_t mantissa = static_cast<std::uint8_t>(descriptor & 7u);
    const std::uint32_t window_log = 10u + exponent;
    const std::uint64_t window_base = std::uint64_t{1} << window_log;
    const std::uint64_t window_add = (window_base >> 3) * mantissa;
    window_limit_ = window_base + window_add;

    if (dictionary_id_size_ != 0) {
        state_ = State::dictionary_id;
    } else if (has_content_size_) {
        state_ = State::content_size;
    } else {
        complete_frame_header();
    }
}

void StreamDecoder::process_dictionary_byte(std::uint8_t byte) {
    dictionary_id_ = static_cast<std::uint32_t>(
        read_le_part(dictionary_id_, byte, dictionary_seen_));
    ++offset_;
    ++header_size_;
    ++dictionary_seen_;

    if (dictionary_seen_ >= dictionary_id_size_) {
        if (has_content_size_) {
            state_ = State::content_size;
        } else {
            complete_frame_header();
        }
    }
}

void StreamDecoder::process_content_size_byte(std::uint8_t byte) {
    content_size_ = read_le_part(content_size_, byte, content_size_seen_);
    ++offset_;
    ++header_size_;
    ++content_size_seen_;

    if (content_size_seen_ >= content_size_field_size_) {
        if (content_size_field_size_ == 2) {
            content_size_ += 256;
        }
        if (single_segment_) {
            window_limit_ = content_size_;
        }
        complete_frame_header();
    }
}

void StreamDecoder::complete_frame_header() {
    constexpr std::uint32_t kMaximumHeaderSize = 4u + 14u;
    if (header_size_ > kMaximumHeaderSize) {
        raise(ErrorCode::invalid_frame_header, offset_ - 1,
              kMessageInvalidHeader);
        return;
    }

    emit(Event{FrameHeaderInfo{
        magic_start_,
        descriptor_offset_,
        offset_,
        header_size_,
        descriptor_,
        single_segment_,
        content_checksum_,
        has_content_size_,
        content_size_,
        window_limit_,
        dictionary_id_,
        dictionary_id_size_,
        content_size_field_size_,
    }});

    block_index_ = 0;
    decoded_total_ = 0;
    decoded_total_known_ = true;
    block_decoded_size_known_ = false;
    state_ = State::block_header_0;
}

void StreamDecoder::process_block_header_byte(std::uint8_t byte) {
    const std::uint64_t byte_offset = offset_;

    if (state_ == State::block_header_0) {
        block_header_offset_ = byte_offset;
        last_block_ = (byte & 1u) != 0;
        block_type_ = static_cast<BlockType>((byte >> 1) & 3u);
        block_header_bytes_[0] = byte;
        ++offset_;
        if (block_type_ == BlockType::reserved) {
            raise(ErrorCode::reserved_block_type, block_header_offset_,
                  kMessageReservedBlock);
            return;
        }
        state_ = State::block_header_1;
        return;
    }

    if (state_ == State::block_header_1) {
        block_header_bytes_[1] = byte;
        ++offset_;
        state_ = State::block_header_2;
        return;
    }

    block_header_bytes_[2] = byte;
    ++offset_;
    block_size_ = static_cast<std::uint32_t>(block_header_bytes_[0] >> 3) |
                  (static_cast<std::uint32_t>(block_header_bytes_[1]) << 5) |
                  (static_cast<std::uint32_t>(block_header_bytes_[2]) << 13);

    if (block_size_ > kMaximumBlockSize) {
        raise(ErrorCode::block_too_large, byte_offset, kMessageBlockTooLarge);
        return;
    }

    payload_size_ = (block_type_ == BlockType::rle) ? 1u : block_size_;
    block_payload_offset_ = offset_;
    payload_consumed_ = 0;
    payload_remaining_ = payload_size_;
    block_decoded_size_known_ = block_type_ != BlockType::compressed;
    block_decoded_size_ = block_decoded_size_known_ ? block_size_ : 0;
    compressed_payload_complete_ = false;
    compressed_buffer_size_ = 0;

    const bool has_size_analyzer =
        options_.use_builtin_compressed_size_analyzer &&
        compressed_size_analyzer_ != nullptr;
    const bool needs_oracle =
        block_type_ == BlockType::compressed && has_content_size_ &&
        (options_.compressed_size_oracle || has_size_analyzer) &&
        options_.buffer_compressed_payload_for_oracle;
    compressed_buffering_ = needs_oracle;

    if (options_.decompressed_size_policy == DecompressedSizePolicy::strict &&
        block_type_ == BlockType::compressed && has_content_size_ &&
        !compressed_buffering_) {
        raise(ErrorCode::malformed_compressed_block, byte_offset,
              kMessageCompressed);
        return;
    }

    emit(Event{BlockHeaderInfo{
        magic_start_,
        block_header_offset_,
        block_payload_offset_,
        payload_size_,
        block_index_,
        block_size_,
        block_type_,
        last_block_,
        block_decoded_size_known_,
        block_decoded_size_,
    }});

    if (block_decoded_size_known_ &&
        !account_decoded(block_decoded_size_, byte_offset)) {
        return;
    }

    state_ = State::block_payload;
    if (payload_remaining_ == 0) {
        complete_block_payload();
    }
}

std::size_t StreamDecoder::process_payload(std::span<const std::uint8_t> input) {
    std::size_t pos = 0;
    while (pos < input.size() && payload_remaining_ != 0 &&
           state_ == State::block_payload) {
        const std::uint64_t wanted = payload_remaining_;
        const std::size_t available = input.size() - pos;
        const std::size_t take = static_cast<std::size_t>(
            std::min<std::uint64_t>(wanted, available));

        if (options_.emit_payload_slices) {
            emit(Event{PayloadSlice{
                magic_start_,
                offset_,
                block_payload_offset_,
                payload_consumed_,
                payload_size_,
                block_index_,
                block_type_,
                input.subspan(pos, take),
                take == wanted,
            }});
        }

        if (compressed_buffering_) {
            if (compressed_buffer_size_ + take > kMaximumBlockSize) {
                raise(ErrorCode::malformed_compressed_block, offset_,
                      kMessageCompressed);
                return pos;
            }
            std::memcpy(compressed_buffer_ + compressed_buffer_size_,
                        input.data() + pos, take);
            compressed_buffer_size_ += take;
        }

        offset_ += take;
        payload_consumed_ += take;
        payload_remaining_ -= take;
        pos += take;

        if (payload_remaining_ == 0) {
            compressed_payload_complete_ =
                block_type_ == BlockType::compressed;
            complete_block_payload();
        }
    }
    return pos;
}

bool StreamDecoder::evaluate_compressed_size() {
    if (!compressed_buffering_) {
        return false;
    }

    std::optional<std::uint64_t> result;
    if (options_.use_builtin_compressed_size_analyzer &&
        compressed_size_analyzer_) {
        result = compressed_size_analyzer_->analyze(
            std::span<const std::uint8_t>(compressed_buffer_,
                                          compressed_buffer_size_));
    }
    if (!result.has_value() && options_.compressed_size_oracle) {
        result = options_.compressed_size_oracle(
            std::span<const std::uint8_t>(compressed_buffer_,
                                          compressed_buffer_size_));
    }
    if (!result.has_value()) {
        if (options_.decompressed_size_policy ==
            DecompressedSizePolicy::strict) {
            raise(ErrorCode::malformed_compressed_block, offset_,
                  kMessageCompressed);
            return false;
        }
        decoded_total_known_ = false;
        return true;
    }

    block_decoded_size_ = *result;
    block_decoded_size_known_ = true;
    return account_decoded(block_decoded_size_, offset_);
}

bool StreamDecoder::account_decoded(std::uint64_t amount,
                                    std::uint64_t error_offset) {
    if (amount > std::numeric_limits<std::uint64_t>::max() - decoded_total_) {
        raise(ErrorCode::decoded_size_overflow, error_offset,
              kMessageDecodedOverflow);
        return false;
    }

    const std::uint64_t next = decoded_total_ + amount;
    if (has_content_size_ && next > content_size_) {
        raise(ErrorCode::content_size_mismatch, error_offset,
              kMessageContentMismatch);
        return false;
    }

    decoded_total_ = next;
    return true;
}

bool StreamDecoder::check_content_at_frame_end() {
    if (!has_content_size_ || !decoded_total_known_) {
        return true;
    }
    if (decoded_total_ != content_size_) {
        raise(ErrorCode::content_size_mismatch, offset_,
              kMessageContentMismatch);
        return false;
    }
    return true;
}

void StreamDecoder::complete_block_payload() {
    if (block_type_ == BlockType::compressed && compressed_payload_complete_) {
        if (compressed_buffering_) {
            if (!evaluate_compressed_size()) {
                return;
            }
        } else {
            decoded_total_known_ = false;
        }
        compressed_payload_complete_ = false;
    }

    ++block_index_;

    if (!last_block_) {
        state_ = State::block_header_0;
        return;
    }

    if (!check_content_at_frame_end()) {
        return;
    }

    if (content_checksum_) {
        checksum_remaining_ = kChecksumSize;
        emit(Event{ChecksumInfo{magic_start_, offset_,
                                static_cast<std::uint32_t>(kChecksumSize)}});
        state_ = State::checksum;
    } else {
        complete_frame();
    }
}

std::size_t StreamDecoder::process_checksum(
    std::span<const std::uint8_t> input) {
    const std::size_t available = input.size();
    const std::size_t take = static_cast<std::size_t>(
        std::min<std::uint64_t>(checksum_remaining_, available));

    offset_ += take;
    checksum_remaining_ -= take;
    if (checksum_remaining_ == 0) {
        complete_frame();
    }
    return take;
}

void StreamDecoder::process_skippable_size_byte(std::uint8_t byte) {
    skippable_size_bytes_[skippable_size_seen_] = byte;
    ++offset_;
    ++skippable_size_seen_;
    if (skippable_size_seen_ < 4) {
        return;
    }

    skippable_payload_size_ = read_le32(skippable_size_bytes_);
    skippable_payload_offset_ = offset_;
    skippable_payload_remaining_ = skippable_payload_size_;

    emit(Event{SkippableFrameInfo{magic_start_, offset_,
                                  skippable_payload_offset_,
                                  skippable_payload_size_, magic_value_}});

    if (skippable_payload_remaining_ == 0) {
        complete_frame();
    } else {
        state_ = State::skippable_payload;
    }
}

std::size_t StreamDecoder::process_skippable_payload(
    std::span<const std::uint8_t> input) {
    const std::size_t take = static_cast<std::size_t>(
        std::min<std::uint64_t>(skippable_payload_remaining_, input.size()));
    offset_ += take;
    skippable_payload_remaining_ -= take;
    if (skippable_payload_remaining_ == 0) {
        complete_frame();
    }
    return take;
}

void StreamDecoder::complete_frame() {
    emit(Event{FrameEndInfo{magic_start_, offset_, decoded_total_,
                            decoded_total_known_, content_checksum_}});
    ++frames_completed_;
    enter_magic();
}

} // namespace zstd_stream
