#include "flac_audit/flac_audit.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

namespace flac_audit {
namespace {

constexpr std::uint8_t kStreamInfoType = 0;
constexpr std::uint8_t kPaddingType = 1;
constexpr std::uint8_t kApplicationType = 2;
constexpr std::uint8_t kSeekTableType = 3;
constexpr std::uint8_t kVorbisCommentType = 4;
constexpr std::uint8_t kCueSheetType = 5;
constexpr std::uint8_t kPictureType = 6;

constexpr std::uint32_t kMaxSampleRate = 655350U;
constexpr std::uint32_t kMaxBlockSize = 65535U;
constexpr std::size_t kSeekPointBytes = 18U;

std::uint16_t load_u16_be(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

std::uint32_t load_u24_be(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 16U) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           static_cast<std::uint32_t>(data[2]);
}

std::uint32_t load_u32_be(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint32_t load_u32_le(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint64_t load_u64_be(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint64_t>(data[0]) << 56U) |
           (static_cast<std::uint64_t>(data[1]) << 48U) |
           (static_cast<std::uint64_t>(data[2]) << 40U) |
           (static_cast<std::uint64_t>(data[3]) << 32U) |
           (static_cast<std::uint64_t>(data[4]) << 24U) |
           (static_cast<std::uint64_t>(data[5]) << 16U) |
           (static_cast<std::uint64_t>(data[6]) << 8U) |
           static_cast<std::uint64_t>(data[7]);
}

class BitReader {
public:
    BitReader(const std::uint8_t* data, std::size_t size, std::uint64_t bit_offset)
        : data_(data),
          total_bits_(static_cast<std::uint64_t>(size) * 8U),
          bit_offset_(bit_offset) {
        if (bit_offset_ > total_bits_) {
            bit_offset_ = total_bits_;
            valid_ = false;
        }
    }

    bool read_bits(unsigned count, std::uint32_t& value) noexcept {
        if (!valid_ || count > 32U || count > remaining_bits()) {
            valid_ = false;
            return false;
        }
        std::uint32_t result = 0;
        for (unsigned index = 0; index < count; ++index) {
            const std::uint64_t absolute = bit_offset_ + index;
            const std::size_t byte_index = static_cast<std::size_t>(absolute / 8U);
            const unsigned bit_index = static_cast<unsigned>(absolute % 8U);
            const unsigned shift = 7U - bit_index;
            const std::uint32_t bit =
                (static_cast<std::uint32_t>(data_[byte_index]) >> shift) & 1U;
            result = (result << 1U) | bit;
        }
        bit_offset_ += count;
        value = result;
        return true;
    }

    bool read_unary(std::uint64_t& zero_count) noexcept {
        std::uint64_t count = 0;
        while (remaining_bits() > 0U) {
            std::uint32_t bit = 0;
            if (!read_bits(1U, bit)) {
                return false;
            }
            if (bit != 0U) {
                zero_count = count;
                return true;
            }
            ++count;
        }
        valid_ = false;
        return false;
    }

    bool skip_bits(std::uint64_t count) noexcept {
        if (!valid_ || count > remaining_bits()) {
            valid_ = false;
            return false;
        }
        bit_offset_ += count;
        return true;
    }

    bool align_to_byte_with_zero_padding() noexcept {
        while (remaining_bits() > 0U && (bit_offset_ % 8U) != 0U) {
            std::uint32_t bit = 0;
            if (!read_bits(1U, bit) || bit != 0U) {
                valid_ = false;
                return false;
            }
        }
        return valid_;
    }

    bool valid() const noexcept { return valid_; }

    std::uint64_t bit_position() const noexcept { return bit_offset_; }

    std::uint64_t remaining_bits() const noexcept {
        if (!valid_ || bit_offset_ > total_bits_) {
            return 0;
        }
        return total_bits_ - bit_offset_;
    }

private:
    const std::uint8_t* data_;
    std::uint64_t total_bits_;
    std::uint64_t bit_offset_;
    bool valid_ = true;
};

enum class Utf8Result {
    Ok,
    Truncated,
    Invalid
};

Utf8Result decode_utf8_number(const std::uint8_t* data, std::size_t available,
                              std::size_t& consumed, std::uint64_t& value) noexcept {
    if (available == 0U) {
        return Utf8Result::Truncated;
    }

    const std::uint8_t first = data[0];
    std::size_t count = 0;
    std::uint64_t minimum = 0;
    std::uint64_t result = 0;

    if (first < 0x80U) {
        count = 1;
        result = first;
    } else if ((first & 0xE0U) == 0xC0U) {
        count = 2;
        minimum = 0x80ULL;
        result = static_cast<std::uint64_t>(first & 0x1FU);
    } else if ((first & 0xF0U) == 0xE0U) {
        count = 3;
        minimum = 0x800ULL;
        result = static_cast<std::uint64_t>(first & 0x0FU);
    } else if ((first & 0xF8U) == 0xF0U) {
        count = 4;
        minimum = 0x10000ULL;
        result = static_cast<std::uint64_t>(first & 0x07U);
    } else if ((first & 0xFCU) == 0xF8U) {
        count = 5;
        minimum = 0x200000ULL;
        result = static_cast<std::uint64_t>(first & 0x03U);
    } else if ((first & 0xFEU) == 0xFCU) {
        count = 6;
        minimum = 0x4000000ULL;
        result = static_cast<std::uint64_t>(first & 0x01U);
    } else if (first == 0xFEU) {
        count = 7;
        minimum = 0x80000000ULL;
        result = 0;
    } else {
        return Utf8Result::Invalid;
    }

    if (available < count) {
        return Utf8Result::Truncated;
    }

    for (std::size_t index = 1; index < count; ++index) {
        const std::uint8_t continuation = data[index];
        if ((continuation & 0xC0U) != 0x80U) {
            return Utf8Result::Invalid;
        }
        result = (result << 6U) |
                 static_cast<std::uint64_t>(continuation & 0x3FU);
    }

    if (count > 1U && result < minimum) {
        return Utf8Result::Invalid;
    }
    if (count == 7U && result > 0xFFFFFFFFFULL) {
        return Utf8Result::Invalid;
    }

    consumed = count;
    value = result;
    return Utf8Result::Ok;
}

class Parser {
public:
    Parser(const std::uint8_t* data, std::size_t size,
           const AuditOptions& options)
        : data_(data), size_(size), options_(options) {}

    AuditReport run() {
        if (size_ > std::numeric_limits<std::uint64_t>::max() / 8U) {
            fail(Status::ResourceLimitExceeded, 0U,
                 "input is too large for the bit reader");
            return std::move(report_);
        }

        if (size_ >= 3U && data_[0] == 'I' && data_[1] == 'D' &&
            data_[2] == '3') {
            fail(Status::ForbiddenId3v2, 0U,
                 "ID3v2 data before the fLaC marker is not allowed");
            return std::move(report_);
        }
        if (size_ < 4U) {
            fail(Status::TruncatedInput, size_,
                 "input is shorter than the fLaC marker");
            return std::move(report_);
        }
        if (!(data_[0] == 'f' && data_[1] == 'L' && data_[2] == 'a' &&
              data_[3] == 'C')) {
            fail(Status::InvalidMagic, 0U, "missing fLaC marker at offset 0");
            return std::move(report_);
        }

        position_ = 4U;
        if (!parse_metadata_chain()) {
            return std::move(report_);
        }
        if (!validate_seek_table_ranges()) {
            return std::move(report_);
        }
        if (options_.validate_frames && !parse_frames()) {
            return std::move(report_);
        }
        return std::move(report_);
    }

private:
    bool fail(Status status, std::size_t offset, const char* message) {
        if (report_.status == Status::Ok) {
            report_.status = status;
            report_.error_offset = offset;
            report_.error_message = message;
        }
        return false;
    }

    bool parse_metadata_chain() {
        bool saw_stream_info = false;
        bool saw_seek_table = false;
        bool saw_last = false;
        std::size_t block_count = 0;

        while (!saw_last) {
            if (position_ == size_) {
                return fail(Status::MissingLastMetadataBlock, position_,
                            "metadata chain ended before an is_last block");
            }
            if (size_ - position_ < 4U) {
                return fail(Status::MetadataHeaderTruncated, position_,
                            "truncated metadata block header");
            }
            if (block_count >= options_.max_metadata_blocks) {
                return fail(Status::ResourceLimitExceeded, position_,
                            "metadata block count limit exceeded");
            }

            const std::size_t header_offset = position_;
            const std::uint8_t first_header_byte = data_[position_];
            const bool is_last = (first_header_byte & 0x80U) != 0U;
            const std::uint8_t type =
                static_cast<std::uint8_t>(first_header_byte & 0x7FU);
            const std::uint32_t length = load_u24_be(data_ + position_ + 1U);
            const std::size_t payload_offset = position_ + 4U;

            if (type == 127U) {
                return fail(Status::InvalidMetadataBlockType, header_offset,
                            "metadata block type 127 is invalid");
            }
            if (type > kPictureType) {
                return fail(Status::ReservedMetadataBlockType, header_offset,
                            "reserved metadata block type");
            }
            if (static_cast<std::size_t>(length) > size_ - payload_offset) {
                return fail(Status::MetadataHeaderTruncated, header_offset,
                            "metadata block length exceeds input");
            }

            if (block_count == 0U) {
                if (type != kStreamInfoType) {
                    return fail(Status::FirstBlockNotStreamInfo, header_offset,
                                "first metadata block must be STREAMINFO");
                }
            } else if (type == kStreamInfoType) {
                return fail(Status::DuplicateStreamInfo, header_offset,
                            "STREAMINFO must appear exactly once");
            }

            if (type == kStreamInfoType) {
                if (length != 34U) {
                    return fail(Status::InvalidStreamInfoLength, header_offset,
                                "STREAMINFO payload must be exactly 34 bytes");
                }
                if (!parse_stream_info(payload_offset, header_offset)) {
                    return false;
                }
                saw_stream_info = true;
            } else if (type == kSeekTableType) {
                if (saw_seek_table) {
                    return fail(Status::DuplicateSeekTable, header_offset,
                                "SEEKTABLE must not be repeated");
                }
                saw_seek_table = true;
                if (!parse_seek_table(payload_offset, length, header_offset)) {
                    return false;
                }
            } else if (type == kVorbisCommentType) {
                if (!parse_vorbis_comment(payload_offset, length,
                                          header_offset)) {
                    return false;
                }
            } else if (type == kPictureType) {
                if (!parse_picture(payload_offset, length, header_offset)) {
                    return false;
                }
            } else if (type == kApplicationType) {
                if (length < 4U) {
                    return fail(Status::MalformedApplication, header_offset,
                                "APPLICATION block needs a four-byte ID");
                }
            } else if (type == kCueSheetType) {
                if (!parse_cue_sheet(payload_offset, length, header_offset)) {
                    return false;
                }
            } else if (type == kPaddingType) {
                // Padding has no internal structure.
            }

            MetadataBlockInfo info;
            info.header_offset = header_offset;
            info.payload_offset = payload_offset;
            info.type = type;
            info.is_last = is_last;
            info.length = length;
            report_.metadata_blocks.push_back(info);

            position_ = payload_offset + static_cast<std::size_t>(length);
            ++block_count;
            saw_last = is_last;
        }

        if (!saw_stream_info) {
            return fail(Status::FirstBlockNotStreamInfo, 4U,
                        "missing STREAMINFO block");
        }

        report_.metadata_end_offset = position_;
        report_.audio_offset = position_;
        report_.audio_bytes = static_cast<std::uint64_t>(size_ - position_);
        return true;
    }

    bool parse_stream_info(std::size_t payload_offset,
                           std::size_t header_offset) {
        const std::uint8_t* payload = data_ + payload_offset;
        StreamInfo info;
        info.min_block_size = load_u16_be(payload);
        info.max_block_size = load_u16_be(payload + 2U);
        info.min_frame_size = load_u24_be(payload + 4U);
        info.max_frame_size = load_u24_be(payload + 7U);

        const std::uint64_t packed = load_u64_be(payload + 10U);
        info.sample_rate = static_cast<std::uint32_t>(packed >> 44U);
        info.channels =
            static_cast<std::uint8_t>(((packed >> 41U) & 0x07ULL) + 1ULL);
        info.bits_per_sample =
            static_cast<std::uint8_t>(((packed >> 36U) & 0x1FULL) + 1ULL);
        info.total_samples = packed & 0xFFFFFFFFFULL;
        std::copy(payload + 18U, payload + 34U, info.md5.begin());

        if (info.min_block_size < 16U) {
            return fail(Status::InvalidStreamInfo, header_offset,
                        "STREAMINFO min_block_size is below 16");
        }
        if (info.min_block_size > info.max_block_size ||
            info.max_block_size > kMaxBlockSize) {
            return fail(Status::InvalidStreamInfo, header_offset,
                        "STREAMINFO block-size range is invalid");
        }
        if (info.max_frame_size > 0U &&
            info.min_frame_size > info.max_frame_size) {
            return fail(Status::InvalidStreamInfo, header_offset,
                        "STREAMINFO frame-size range is invalid");
        }
        if (info.sample_rate < 1U || info.sample_rate > kMaxSampleRate) {
            return fail(Status::InvalidStreamInfo, header_offset,
                        "STREAMINFO sample rate is outside [1, 655350]");
        }
        if (info.channels < 1U || info.channels > 8U) {
            return fail(Status::InvalidStreamInfo, header_offset,
                        "STREAMINFO channel count is outside [1, 8]");
        }
        if (info.bits_per_sample < 4U || info.bits_per_sample > 32U) {
            return fail(Status::InvalidStreamInfo, header_offset,
                        "STREAMINFO bit depth is outside [4, 32]");
        }

        report_.stream_info = info;
        return true;
    }

    bool parse_seek_table(std::size_t payload_offset, std::uint32_t length,
                          std::size_t header_offset) {
        if ((length % static_cast<std::uint32_t>(kSeekPointBytes)) != 0U) {
            return fail(Status::InvalidSeekTableLength, header_offset,
                        "SEEKTABLE length is not a multiple of 18");
        }

        std::uint64_t previous_sample = 0;
        std::uint64_t previous_offset = 0;
        bool have_real_point = false;
        const std::size_t count = static_cast<std::size_t>(length) /
                                  kSeekPointBytes;
        for (std::size_t index = 0; index < count; ++index) {
            const std::uint8_t* entry =
                data_ + payload_offset + index * kSeekPointBytes;
            SeekPoint point;
            point.sample_number = load_u64_be(entry);
            point.stream_offset = load_u64_be(entry + 8U);
            point.frame_samples = static_cast<std::uint32_t>(
                load_u16_be(entry + 16U));
            point.placeholder =
                point.sample_number == std::numeric_limits<std::uint64_t>::max() &&
                point.stream_offset == std::numeric_limits<std::uint64_t>::max() &&
                point.frame_samples == 0xFFFFU;

            if (!point.placeholder) {
                if (have_real_point) {
                    if (point.sample_number <= previous_sample) {
                        return fail(Status::SeekTableNotSorted,
                                    payload_offset + index * kSeekPointBytes,
                                    "SEEKTABLE sample numbers are not strictly "
                                    "increasing");
                    }
                    if (point.stream_offset <= previous_offset) {
                        return fail(Status::SeekTableNotSorted,
                                    payload_offset + index * kSeekPointBytes,
                                    "SEEKTABLE stream offsets are not strictly "
                                    "increasing");
                    }
                }
                previous_sample = point.sample_number;
                previous_offset = point.stream_offset;
                have_real_point = true;
            }
            report_.seek_points.push_back(point);
        }
        return true;
    }

    bool parse_vorbis_comment(std::size_t payload_offset, std::uint32_t length,
                              std::size_t header_offset) {
        const std::uint8_t* payload = data_ + payload_offset;
        const std::size_t block_length = static_cast<std::size_t>(length);
        std::size_t cursor = 0;

        if (block_length - cursor < 4U) {
            return fail(Status::MalformedVorbisComment, header_offset,
                        "VORBIS_COMMENT is missing vendor_length");
        }
        const std::uint32_t vendor_length = load_u32_le(payload + cursor);
        cursor += 4U;
        if (static_cast<std::size_t>(vendor_length) >
            block_length - cursor) {
            return fail(Status::VorbisCommentOverflow, header_offset,
                        "VORBIS_COMMENT vendor_length exceeds the block");
        }
        cursor += static_cast<std::size_t>(vendor_length);

        if (block_length - cursor < 4U) {
            return fail(Status::MalformedVorbisComment, header_offset,
                        "VORBIS_COMMENT is missing the comment count");
        }
        const std::uint32_t comment_count = load_u32_le(payload + cursor);
        cursor += 4U;

        const std::size_t maximum_comments = (block_length - cursor) / 4U;
        if (static_cast<std::size_t>(comment_count) > maximum_comments) {
            return fail(Status::VorbisCommentOverflow, header_offset,
                        "VORBIS_COMMENT count cannot fit in the block");
        }

        for (std::uint32_t index = 0; index < comment_count; ++index) {
            if (block_length - cursor < 4U) {
                return fail(Status::MalformedVorbisComment, header_offset,
                            "VORBIS_COMMENT is missing a comment length");
            }
            const std::uint32_t comment_length =
                load_u32_le(payload + cursor);
            cursor += 4U;
            if (static_cast<std::size_t>(comment_length) >
                block_length - cursor) {
                return fail(Status::VorbisCommentOverflow, header_offset,
                            "VORBIS_COMMENT comment_length exceeds the block");
            }
            cursor += static_cast<std::size_t>(comment_length);
        }

        if (cursor != block_length) {
            return fail(Status::MalformedVorbisComment, header_offset,
                        "VORBIS_COMMENT does not consume the exact block length");
        }
        return true;
    }

    bool parse_picture(std::size_t payload_offset, std::uint32_t length,
                       std::size_t header_offset) {
        const std::uint8_t* payload = data_ + payload_offset;
        const std::size_t block_length = static_cast<std::size_t>(length);
        std::size_t cursor = 0;

        if (block_length < 32U) {
            return fail(Status::MalformedPicture, header_offset,
                        "PICTURE block is shorter than its fixed fields");
        }

        cursor += 4U;  // picture type
        const std::uint32_t mime_length = load_u32_be(payload + cursor);
        cursor += 4U;
        if (static_cast<std::size_t>(mime_length) > block_length - cursor) {
            return fail(Status::MalformedPicture, header_offset,
                        "PICTURE MIME length exceeds the block");
        }
        cursor += static_cast<std::size_t>(mime_length);

        if (block_length - cursor < 4U) {
            return fail(Status::MalformedPicture, header_offset,
                        "PICTURE description length is truncated");
        }
        const std::uint32_t description_length = load_u32_be(payload + cursor);
        cursor += 4U;
        if (static_cast<std::size_t>(description_length) >
            block_length - cursor) {
            return fail(Status::MalformedPicture, header_offset,
                        "PICTURE description length exceeds the block");
        }
        cursor += static_cast<std::size_t>(description_length);

        if (block_length - cursor < 20U) {
            return fail(Status::MalformedPicture, header_offset,
                        "PICTURE is missing image metadata");
        }
        const std::uint32_t width = load_u32_be(payload + cursor);
        const std::uint32_t height = load_u32_be(payload + cursor + 4U);
        cursor += 8U;
        cursor += 4U;  // color depth
        cursor += 4U;  // indexed-color count
        const std::uint32_t image_length = load_u32_be(payload + cursor);
        cursor += 4U;

        const std::uint64_t pixels =
            static_cast<std::uint64_t>(width) *
            static_cast<std::uint64_t>(height);
        if (pixels > options_.max_picture_pixels) {
            return fail(Status::PictureTooLarge, header_offset,
                        "PICTURE pixel count exceeds the configured limit");
        }
        if (static_cast<std::size_t>(image_length) != block_length - cursor) {
            return fail(Status::MalformedPicture, header_offset,
                        "PICTURE image data does not consume the exact block");
        }
        return true;
    }

    bool parse_cue_sheet(std::size_t payload_offset, std::uint32_t length,
                         std::size_t header_offset) {
        const std::uint8_t* payload = data_ + payload_offset;
        const std::size_t block_length = static_cast<std::size_t>(length);
        std::size_t cursor = 0;

        if (block_length < 396U) {
            return fail(Status::MalformedCueSheet, header_offset,
                        "CUESHEET is shorter than its fixed fields");
        }
        cursor += 396U;
        const std::uint8_t track_count = payload[cursor];
        cursor += 1U;

        for (std::uint8_t track = 0; track < track_count; ++track) {
            if (block_length - cursor < 35U) {
                return fail(Status::MalformedCueSheet, header_offset,
                            "CUESHEET track is truncated");
            }
            cursor += 35U;
            const std::uint8_t index_count = payload[cursor];
            cursor += 1U;
            const std::size_t index_bytes =
                static_cast<std::size_t>(index_count) * 12U;
            if (index_bytes > block_length - cursor) {
                return fail(Status::MalformedCueSheet, header_offset,
                            "CUESHEET indices are truncated");
            }
            cursor += index_bytes;
        }

        if (cursor != block_length) {
            return fail(Status::MalformedCueSheet, header_offset,
                        "CUESHEET does not consume the exact block length");
        }
        return true;
    }

    bool validate_seek_table_ranges() {
        for (const SeekPoint& point : report_.seek_points) {
            if (point.placeholder) {
                continue;
            }
            if (point.stream_offset >= report_.audio_bytes) {
                return fail(Status::SeekTableOffsetOutOfRange,
                            report_.metadata_end_offset,
                            "SEEKTABLE stream offset is outside frame data");
            }
            if (report_.stream_info.total_samples > 0U &&
                point.sample_number >= report_.stream_info.total_samples) {
                return fail(Status::SeekTableOffsetOutOfRange,
                            report_.metadata_end_offset,
                            "SEEKTABLE sample number is outside the stream");
            }
        }
        return true;
    }

    bool parse_frames() {
        bool have_previous = false;
        bool previous_variable = false;
        std::uint64_t expected_sample = 0;
        std::uint64_t decoded_samples = 0;
        std::size_t frame_count = 0;

        while (position_ < size_) {
            if (frame_count >= options_.max_frames) {
                return fail(Status::ResourceLimitExceeded, position_,
                            "audio frame count limit exceeded");
            }

            FrameInfo frame;
            if (!parse_one_frame(position_, frame)) {
                return false;
            }

            if (options_.enforce_frame_sequence) {
                if (!have_previous) {
                    if (frame.number != 0U) {
                        return fail(Status::FrameSequenceError, frame.offset,
                                    "first frame number or sample number must "
                                    "be zero");
                    }
                } else {
                    if (frame.variable_blocking != previous_variable) {
                        return fail(Status::FrameSequenceError, frame.offset,
                                    "blocking strategy changed between frames");
                    }
                    if (frame.variable_blocking) {
                        if (frame.number != expected_sample) {
                            return fail(Status::FrameSequenceError, frame.offset,
                                        "variable-block sample number is not "
                                        "contiguous");
                        }
                    } else if (frame.number == 0U) {
                        return fail(Status::FrameSequenceError, frame.offset,
                                    "fixed-block frame number did not advance");
                    }
                }

                if (!frame.variable_blocking && have_previous) {
                    const FrameInfo& previous = report_.frames.back();
                    if (frame.number != previous.number + 1U) {
                        return fail(Status::FrameSequenceError, frame.offset,
                                    "fixed-block frame number is not contiguous");
                    }
                }
            }

            if (options_.enforce_streaminfo_consistency) {
                if (frame.channels != report_.stream_info.channels ||
                    frame.bits_per_sample !=
                        report_.stream_info.bits_per_sample ||
                    frame.sample_rate != report_.stream_info.sample_rate) {
                    return fail(Status::FrameParameterMismatch, frame.offset,
                                "frame parameters do not match STREAMINFO");
                }
                if (frame.block_size > report_.stream_info.max_block_size) {
                    return fail(Status::FrameParameterMismatch, frame.offset,
                                "frame block size exceeds the STREAMINFO "
                                "maximum");
                }
            }

            if (decoded_samples >
                std::numeric_limits<std::uint64_t>::max() -
                    static_cast<std::uint64_t>(frame.block_size)) {
                return fail(Status::ResourceLimitExceeded, frame.offset,
                            "decoded sample count overflow");
            }
            expected_sample += static_cast<std::uint64_t>(frame.block_size);
            decoded_samples += static_cast<std::uint64_t>(frame.block_size);

            if (report_.stream_info.total_samples > 0U &&
                decoded_samples > report_.stream_info.total_samples) {
                return fail(Status::SampleCountMismatch, frame.offset,
                            "frames contain more samples than STREAMINFO");
            }

            previous_variable = frame.variable_blocking;
            have_previous = true;
            report_.frames.push_back(frame);
            position_ = frame.offset + frame.size;
            ++frame_count;
        }

        if (report_.stream_info.total_samples > 0U &&
            decoded_samples != report_.stream_info.total_samples) {
            return fail(Status::SampleCountMismatch, position_,
                        "decoded sample count does not match STREAMINFO");
        }
        if (options_.enforce_streaminfo_consistency) {
            for (std::size_t index = 0; index + 1U < report_.frames.size();
                 ++index) {
                if (report_.frames[index].block_size <
                    report_.stream_info.min_block_size) {
                    return fail(
                        Status::FrameParameterMismatch,
                        report_.frames[index].offset,
                        "a non-final frame is smaller than STREAMINFO "
                        "min_block_size");
                }
            }
        }
        if (report_.stream_info.total_samples > 0U && frame_count == 0U) {
            return fail(Status::SampleCountMismatch, position_,
                        "STREAMINFO declares samples but no frames exist");
        }
        return true;
    }

    bool parse_one_frame(std::size_t start, FrameInfo& frame) {
        if (start >= size_) {
            return fail(Status::FrameTruncated, start, "missing audio frame");
        }
        if (size_ - start < 2U) {
            return fail(Status::FrameTruncated, start,
                        "truncated frame sync code");
        }
        if (data_[start] != 0xFFU ||
            (data_[start + 1U] & 0xFEU) != 0xF8U) {
            return fail(Status::InvalidFrameSync, start,
                        "frame sync code or reserved bit is invalid");
        }
        if (size_ - start < 5U) {
            return fail(Status::FrameTruncated, start,
                        "truncated frame header");
        }

        const bool variable_blocking = (data_[start + 1U] & 0x01U) != 0U;
        const std::uint8_t block_size_code =
            static_cast<std::uint8_t>(data_[start + 2U] >> 4U);
        const std::uint8_t sample_rate_code =
            static_cast<std::uint8_t>(data_[start + 2U] & 0x0FU);
        const std::uint8_t channel_assignment =
            static_cast<std::uint8_t>(data_[start + 3U] >> 4U);
        const std::uint8_t bits_per_sample_code =
            static_cast<std::uint8_t>((data_[start + 3U] >> 1U) & 0x07U);

        if ((data_[start + 3U] & 0x01U) != 0U) {
            return fail(Status::ReservedFrameHeader, start + 3U,
                        "reserved frame-header bit is set");
        }
        if (block_size_code == 0U) {
            return fail(Status::ReservedFrameHeader, start + 2U,
                        "reserved block-size code 0000");
        }
        if (sample_rate_code == 15U) {
            return fail(Status::ReservedFrameHeader, start + 2U,
                        "reserved sample-rate code 1111");
        }
        if (bits_per_sample_code == 3U || bits_per_sample_code == 7U) {
            return fail(Status::ReservedFrameHeader, start + 3U,
                        "reserved bit-depth code");
        }
        if (channel_assignment > 10U) {
            return fail(Status::ReservedFrameHeader, start + 3U,
                        "reserved channel assignment");
        }

        std::size_t cursor = start + 4U;
        std::size_t number_bytes = 0;
        std::uint64_t number = 0;
        const Utf8Result utf8_result =
            decode_utf8_number(data_ + cursor, size_ - cursor, number_bytes,
                               number);
        if (utf8_result == Utf8Result::Truncated) {
            return fail(Status::FrameTruncated, cursor,
                        "truncated UTF-8 frame/sample number");
        }
        if (utf8_result == Utf8Result::Invalid) {
            return fail(Status::InvalidFrameHeaderUtf8, cursor,
                        "invalid or overlong UTF-8 frame/sample number");
        }
        cursor += number_bytes;

        std::uint32_t block_size = 0;
        if (block_size_code == 1U) {
            block_size = 192U;
        } else if (block_size_code >= 2U && block_size_code <= 5U) {
            block_size = 576U << (block_size_code - 2U);
        } else if (block_size_code == 6U) {
            if (size_ - cursor < 1U) {
                return fail(Status::FrameTruncated, cursor,
                            "missing 8-bit block-size field");
            }
            block_size =
                static_cast<std::uint32_t>(data_[cursor]) + 1U;
            ++cursor;
        } else if (block_size_code == 7U) {
            if (size_ - cursor < 2U) {
                return fail(Status::FrameTruncated, cursor,
                            "missing 16-bit block-size field");
            }
            block_size = static_cast<std::uint32_t>(
                             load_u16_be(data_ + cursor)) +
                         1U;
            cursor += 2U;
        } else {
            block_size = 256U << (block_size_code - 8U);
        }

        std::uint32_t sample_rate = 0;
        switch (sample_rate_code) {
            case 0:
                sample_rate = report_.stream_info.sample_rate;
                break;
            case 1:
                sample_rate = 88200U;
                break;
            case 2:
                sample_rate = 176400U;
                break;
            case 3:
                sample_rate = 192000U;
                break;
            case 4:
                sample_rate = 8000U;
                break;
            case 5:
                sample_rate = 16000U;
                break;
            case 6:
                sample_rate = 22050U;
                break;
            case 7:
                sample_rate = 24000U;
                break;
            case 8:
                sample_rate = 32000U;
                break;
            case 9:
                sample_rate = 44100U;
                break;
            case 10:
                sample_rate = 48000U;
                break;
            case 11:
                sample_rate = 96000U;
                break;
            case 12:
                if (size_ - cursor < 1U) {
                    return fail(Status::FrameTruncated, cursor,
                                "missing 8-bit sample-rate field");
                }
                sample_rate =
                    static_cast<std::uint32_t>(data_[cursor]) * 1000U;
                ++cursor;
                break;
            case 13:
                if (size_ - cursor < 2U) {
                    return fail(Status::FrameTruncated, cursor,
                                "missing 16-bit sample-rate field");
                }
                sample_rate =
                    static_cast<std::uint32_t>(load_u16_be(data_ + cursor));
                cursor += 2U;
                break;
            case 14:
                if (size_ - cursor < 2U) {
                    return fail(Status::FrameTruncated, cursor,
                                "missing 16-bit sample-rate field");
                }
                sample_rate =
                    static_cast<std::uint32_t>(load_u16_be(data_ + cursor)) *
                    10U;
                cursor += 2U;
                break;
            default:
                return fail(Status::ReservedFrameHeader, start + 2U,
                            "reserved sample-rate code");
        }

        if (block_size < 16U || block_size > kMaxBlockSize) {
            return fail(Status::ReservedFrameHeader, start + 2U,
                        "frame block size is outside [16, 65535]");
        }
        if (sample_rate < 1U || sample_rate > kMaxSampleRate) {
            return fail(Status::ReservedFrameHeader, start + 2U,
                        "frame sample rate is outside [1, 655350]");
        }

        std::uint8_t channels = 0;
        if (channel_assignment <= 7U) {
            channels = static_cast<std::uint8_t>(channel_assignment + 1U);
        } else {
            channels = 2U;
        }

        std::uint8_t bits_per_sample = 0;
        switch (bits_per_sample_code) {
            case 0:
                bits_per_sample = report_.stream_info.bits_per_sample;
                break;
            case 1:
                bits_per_sample = 8U;
                break;
            case 2:
                bits_per_sample = 12U;
                break;
            case 4:
                bits_per_sample = 16U;
                break;
            case 5:
                bits_per_sample = 20U;
                break;
            case 6:
                bits_per_sample = 24U;
                break;
            default:
                return fail(Status::ReservedFrameHeader, start + 3U,
                            "reserved bit-depth code");
        }
        if (bits_per_sample < 4U || bits_per_sample > 32U) {
            return fail(Status::ReservedFrameHeader, start + 3U,
                        "frame bit depth is outside [4, 32]");
        }

        if (size_ - cursor < 1U) {
            return fail(Status::FrameTruncated, cursor,
                        "missing frame-header CRC-8");
        }
        const std::size_t header_crc_offset = cursor;
        const std::uint8_t stored_header_crc = data_[cursor];
        const std::uint8_t computed_header_crc =
            crc8(data_ + start, header_crc_offset - start);
        if (stored_header_crc != computed_header_crc) {
            return fail(Status::FrameHeaderCrcMismatch, header_crc_offset,
                        "frame-header CRC-8 mismatch");
        }
        cursor += 1U;

        BitReader bits(data_, size_,
                       static_cast<std::uint64_t>(cursor) * 8U);
        for (std::uint8_t channel = 0; channel < channels; ++channel) {
            std::uint32_t channel_bits = bits_per_sample;
            if (channel_assignment == 8U) {
                if (channel == 1U) {
                    channel_bits += 1U;
                }
            } else if (channel_assignment == 9U) {
                if (channel == 0U) {
                    channel_bits += 1U;
                }
            } else if (channel_assignment == 10U) {
                if (channel == 1U) {
                    channel_bits += 1U;
                }
            }
            if (!parse_subframe(bits, block_size, channel_bits)) {
                return false;
            }
        }

        if (!bits.align_to_byte_with_zero_padding()) {
            return fail(Status::InvalidSubframe, start,
                        "non-zero frame padding or truncated subframes");
        }
        const std::uint64_t crc_bit_position = bits.bit_position();
        if ((crc_bit_position % 8U) != 0U) {
            return fail(Status::InvalidSubframe, start,
                        "subframes did not end on a byte boundary");
        }
        const std::uint64_t crc_offset_64 = crc_bit_position / 8U;
        if (crc_offset_64 > std::numeric_limits<std::size_t>::max()) {
            return fail(Status::ResourceLimitExceeded, start,
                        "frame CRC offset does not fit size_t");
        }
        const std::size_t crc_offset =
            static_cast<std::size_t>(crc_offset_64);
        if (crc_offset > size_ || size_ - crc_offset < 2U) {
            return fail(Status::FrameTruncated, crc_offset,
                        "frame is missing its CRC-16");
        }
        const std::uint16_t stored_crc16 =
            load_u16_be(data_ + crc_offset);
        const std::uint16_t computed_crc16 =
            crc16(data_ + start, crc_offset - start);
        if (stored_crc16 != computed_crc16) {
            return fail(Status::FrameCrcMismatch, crc_offset,
                        "frame CRC-16 mismatch");
        }

        frame.offset = start;
        frame.size = crc_offset + 2U - start;
        frame.variable_blocking = variable_blocking;
        frame.sample_number_is_frame = !variable_blocking;
        frame.number = number;
        frame.first_sample =
            variable_blocking
                ? number
                : number * static_cast<std::uint64_t>(block_size);
        frame.block_size = block_size;
        frame.sample_rate = sample_rate;
        frame.channels = channels;
        frame.bits_per_sample = bits_per_sample;
        frame.header_crc8 = stored_header_crc;
        frame.crc16 = stored_crc16;
        return true;
    }

    bool parse_subframe(BitReader& bits, std::uint32_t block_size,
                        std::uint32_t bits_per_sample) {
        std::uint32_t zero_bit = 0;
        std::uint32_t subframe_type = 0;
        std::uint32_t wasted_flag = 0;
        if (!bits.read_bits(1U, zero_bit) ||
            !bits.read_bits(6U, subframe_type) ||
            !bits.read_bits(1U, wasted_flag)) {
            return fail(Status::InvalidSubframe, position_,
                        "truncated subframe header");
        }
        if (zero_bit != 0U) {
            return fail(Status::InvalidSubframe, position_,
                        "subframe zero padding bit is set");
        }

        std::uint32_t channel_bits = bits_per_sample;
        if (wasted_flag != 0U) {
            std::uint64_t zero_count = 0;
            if (!bits.read_unary(zero_count) ||
                zero_count >= static_cast<std::uint64_t>(channel_bits)) {
                return fail(Status::InvalidSubframe, position_,
                            "invalid wasted-bits count");
            }
            channel_bits -=
                static_cast<std::uint32_t>(zero_count) + 1U;
        }
        if (channel_bits == 0U) {
            return fail(Status::InvalidSubframe, position_,
                        "subframe has no sample bits");
        }

        if (subframe_type == 0U) {
            return skip_or_fail(bits, channel_bits, Status::InvalidSubframe,
                                "truncated constant subframe");
        }
        if (subframe_type == 1U) {
            const std::uint64_t sample_bits =
                static_cast<std::uint64_t>(block_size) * channel_bits;
            return skip_or_fail(bits, sample_bits, Status::InvalidSubframe,
                                "truncated verbatim subframe");
        }

        if (subframe_type >= 8U && subframe_type <= 12U) {
            const std::uint32_t order = subframe_type - 8U;
            const std::uint64_t warmup_bits =
                static_cast<std::uint64_t>(order) * channel_bits;
            if (!skip_or_fail(bits, warmup_bits, Status::InvalidSubframe,
                              "truncated fixed-predictor warmup")) {
                return false;
            }
            return parse_residual(bits, block_size, order);
        }

        if (subframe_type >= 32U) {
            const std::uint32_t order = subframe_type - 31U;
            const std::uint64_t warmup_bits =
                static_cast<std::uint64_t>(order) * channel_bits;
            if (!skip_or_fail(bits, warmup_bits, Status::InvalidSubframe,
                              "truncated LPC warmup")) {
                return false;
            }

            std::uint32_t precision_code = 0;
            if (!bits.read_bits(4U, precision_code)) {
                return fail(Status::InvalidSubframe, position_,
                            "truncated LPC precision field");
            }
            if (precision_code == 15U) {
                return fail(Status::InvalidSubframe, position_,
                            "reserved LPC precision value");
            }
            const std::uint32_t precision = precision_code + 1U;
            if (!skip_or_fail(bits, 5U, Status::InvalidSubframe,
                              "truncated LPC shift")) {
                return false;
            }
            const std::uint64_t coefficient_bits =
                static_cast<std::uint64_t>(order) * precision;
            if (!skip_or_fail(bits, coefficient_bits, Status::InvalidSubframe,
                              "truncated LPC coefficients")) {
                return false;
            }
            return parse_residual(bits, block_size, order);
        }

        return fail(Status::InvalidSubframe, position_,
                    "reserved subframe type");
    }

    bool parse_residual(BitReader& bits, std::uint32_t block_size,
                        std::uint32_t predictor_order) {
        std::uint32_t method = 0;
        std::uint32_t partition_order = 0;
        if (!bits.read_bits(2U, method) ||
            !bits.read_bits(4U, partition_order)) {
            return fail(Status::InvalidResidual, position_,
                        "truncated residual header");
        }

        std::uint32_t parameter_bits = 0;
        if (method == 0U) {
            parameter_bits = 4U;
        } else if (method == 1U) {
            parameter_bits = 5U;
        } else {
            return fail(Status::InvalidResidual, position_,
                        "reserved residual coding method");
        }

        const std::uint32_t partitions = 1U << partition_order;
        if (block_size % partitions != 0U) {
            return fail(Status::InvalidResidual, position_,
                        "block size is not divisible by residual partitions");
        }
        const std::uint32_t partition_samples = block_size / partitions;
        const std::uint32_t escape_parameter =
            (1U << parameter_bits) - 1U;

        for (std::uint32_t partition = 0; partition < partitions;
             ++partition) {
            std::uint32_t parameter = 0;
            if (!bits.read_bits(parameter_bits, parameter)) {
                return fail(Status::InvalidResidual, position_,
                            "truncated Rice parameter");
            }

            std::uint32_t sample_count = partition_samples;
            if (partition == 0U) {
                if (sample_count < predictor_order) {
                    return fail(Status::InvalidResidual, position_,
                                "predictor order exceeds the first partition");
                }
                sample_count -= predictor_order;
            }

            if (parameter == escape_parameter) {
                std::uint32_t raw_width = 0;
                if (!bits.read_bits(5U, raw_width)) {
                    return fail(Status::InvalidResidual, position_,
                                "truncated escape sample width");
                }
                const std::uint64_t skip_count =
                    static_cast<std::uint64_t>(sample_count) * raw_width;
                if (!skip_or_fail(bits, skip_count, Status::InvalidResidual,
                                  "truncated escaped residual samples")) {
                    return false;
                }
                continue;
            }

            for (std::uint32_t sample = 0; sample < sample_count; ++sample) {
                std::uint64_t quotient = 0;
                if (!bits.read_unary(quotient) ||
                    !skip_or_fail(bits, parameter, Status::InvalidResidual,
                                  "truncated Rice remainder")) {
                    return fail(Status::InvalidResidual, position_,
                                "truncated Rice-coded residual");
                }
            }
        }
        return true;
    }

    bool skip_or_fail(BitReader& bits, std::uint64_t count, Status status,
                      const char* message) {
        if (!bits.skip_bits(count)) {
            return fail(status, position_, message);
        }
        return true;
    }

    const std::uint8_t* data_;
    std::size_t size_;
    const AuditOptions& options_;
    AuditReport report_;
    std::size_t position_ = 0;
};

}  // namespace

const char* status_message(Status status) noexcept {
    switch (status) {
        case Status::Ok:
            return "ok";
        case Status::TruncatedInput:
            return "truncated input";
        case Status::ForbiddenId3v2:
            return "ID3v2 before fLaC is forbidden";
        case Status::InvalidMagic:
            return "invalid fLaC marker";
        case Status::MetadataHeaderTruncated:
            return "truncated metadata header or payload";
        case Status::InvalidMetadataBlockType:
            return "invalid metadata block type";
        case Status::ReservedMetadataBlockType:
            return "reserved metadata block type";
        case Status::MissingLastMetadataBlock:
            return "missing last metadata block";
        case Status::FirstBlockNotStreamInfo:
            return "first block is not STREAMINFO";
        case Status::InvalidStreamInfoLength:
            return "STREAMINFO length is not 34";
        case Status::DuplicateStreamInfo:
            return "duplicate STREAMINFO";
        case Status::InvalidStreamInfo:
            return "invalid STREAMINFO field";
        case Status::DuplicateSeekTable:
            return "duplicate SEEKTABLE";
        case Status::InvalidSeekTableLength:
            return "invalid SEEKTABLE length";
        case Status::SeekTableNotSorted:
            return "SEEKTABLE is not strictly ordered";
        case Status::SeekTableOffsetOutOfRange:
            return "SEEKTABLE offset or sample is out of range";
        case Status::MalformedVorbisComment:
            return "malformed VORBIS_COMMENT";
        case Status::VorbisCommentOverflow:
            return "VORBIS_COMMENT length overflow";
        case Status::MalformedPicture:
            return "malformed PICTURE";
        case Status::PictureTooLarge:
            return "PICTURE dimensions exceed the limit";
        case Status::MalformedApplication:
            return "malformed APPLICATION block";
        case Status::MalformedCueSheet:
            return "malformed CUESHEET";
        case Status::InvalidFrameSync:
            return "invalid frame sync";
        case Status::ReservedFrameHeader:
            return "reserved frame-header encoding";
        case Status::InvalidFrameHeaderUtf8:
            return "invalid UTF-8 frame/sample number";
        case Status::FrameHeaderCrcMismatch:
            return "frame-header CRC-8 mismatch";
        case Status::FrameTruncated:
            return "truncated frame";
        case Status::FrameCrcMismatch:
            return "frame CRC-16 mismatch";
        case Status::InvalidSubframe:
            return "invalid subframe";
        case Status::InvalidResidual:
            return "invalid residual";
        case Status::FrameParameterMismatch:
            return "frame parameters do not match STREAMINFO";
        case Status::FrameSequenceError:
            return "frame sequence is not contiguous";
        case Status::SampleCountMismatch:
            return "sample count does not match STREAMINFO";
        case Status::TrailingData:
            return "unindexed trailing data";
        case Status::ResourceLimitExceeded:
            return "resource limit exceeded";
    }
    return "unknown status";
}

std::uint8_t crc8(const std::uint8_t* data, std::size_t size) noexcept {
    std::uint8_t crc = 0U;
    for (std::size_t index = 0; index < size; ++index) {
        crc = static_cast<std::uint8_t>(crc ^ data[index]);
        for (unsigned bit = 0; bit < 8U; ++bit) {
            if ((crc & 0x80U) != 0U) {
                crc = static_cast<std::uint8_t>(
                    (static_cast<unsigned>(crc) << 1U) ^ 0x07U);
            } else {
                crc = static_cast<std::uint8_t>(
                    static_cast<unsigned>(crc) << 1U);
            }
        }
    }
    return crc;
}

std::uint16_t crc16(const std::uint8_t* data, std::size_t size) noexcept {
    std::uint16_t crc = 0U;
    for (std::size_t index = 0; index < size; ++index) {
        crc = static_cast<std::uint16_t>(
            crc ^ static_cast<std::uint16_t>(
                      static_cast<std::uint16_t>(data[index]) << 8U));
        for (unsigned bit = 0; bit < 8U; ++bit) {
            if ((crc & 0x8000U) != 0U) {
                crc = static_cast<std::uint16_t>(
                    (static_cast<unsigned>(crc) << 1U) ^ 0x8005U);
            } else {
                crc = static_cast<std::uint16_t>(
                    static_cast<unsigned>(crc) << 1U);
            }
        }
    }
    return crc;
}

AuditReport audit_flac(const std::uint8_t* data, std::size_t size,
                       const AuditOptions& options) {
    if (data == nullptr && size != 0U) {
        AuditReport report;
        report.status = Status::TruncatedInput;
        report.error_message = "null input pointer with non-zero size";
        return report;
    }
    if (data == nullptr) {
        AuditReport report;
        report.status = Status::TruncatedInput;
        report.error_message = "null input pointer";
        return report;
    }
    Parser parser(data, size, options);
    return parser.run();
}

AuditReport audit_flac(const std::vector<std::uint8_t>& data,
                       const AuditOptions& options) {
    return audit_flac(data.data(), data.size(), options);
}

bool validate_flac(const std::uint8_t* data, std::size_t size,
                   const AuditOptions& options) {
    return audit_flac(data, size, options).ok();
}

bool validate_flac(const std::vector<std::uint8_t>& data,
                   const AuditOptions& options) {
    return validate_flac(data.data(), data.size(), options);
}

}  // namespace flac_audit
