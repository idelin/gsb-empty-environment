#ifndef FLAC_AUDIT_FLAC_AUDIT_H
#define FLAC_AUDIT_FLAC_AUDIT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace flac_audit {

enum class Status : std::uint8_t {
    Ok = 0,
    TruncatedInput,
    ForbiddenId3v2,
    InvalidMagic,
    MetadataHeaderTruncated,
    InvalidMetadataBlockType,
    ReservedMetadataBlockType,
    MissingLastMetadataBlock,
    FirstBlockNotStreamInfo,
    InvalidStreamInfoLength,
    DuplicateStreamInfo,
    InvalidStreamInfo,
    DuplicateSeekTable,
    InvalidSeekTableLength,
    SeekTableNotSorted,
    SeekTableOffsetOutOfRange,
    MalformedVorbisComment,
    VorbisCommentOverflow,
    MalformedPicture,
    PictureTooLarge,
    MalformedApplication,
    MalformedCueSheet,
    InvalidFrameSync,
    ReservedFrameHeader,
    InvalidFrameHeaderUtf8,
    FrameHeaderCrcMismatch,
    FrameTruncated,
    FrameCrcMismatch,
    InvalidSubframe,
    InvalidResidual,
    FrameParameterMismatch,
    FrameSequenceError,
    SampleCountMismatch,
    TrailingData,
    ResourceLimitExceeded
};

const char* status_message(Status status) noexcept;

struct StreamInfo {
    std::uint16_t min_block_size = 0;
    std::uint16_t max_block_size = 0;
    std::uint32_t min_frame_size = 0;
    std::uint32_t max_frame_size = 0;
    std::uint32_t sample_rate = 0;
    std::uint8_t channels = 0;
    std::uint8_t bits_per_sample = 0;
    std::uint64_t total_samples = 0;
    std::array<std::uint8_t, 16> md5{};
};

struct MetadataBlockInfo {
    std::size_t header_offset = 0;
    std::size_t payload_offset = 0;
    std::uint8_t type = 0;
    bool is_last = false;
    std::uint32_t length = 0;
};

struct SeekPoint {
    std::uint64_t sample_number = 0;
    std::uint64_t stream_offset = 0;
    std::uint32_t frame_samples = 0;
    bool placeholder = false;
};

struct FrameInfo {
    std::size_t offset = 0;
    std::size_t size = 0;
    bool variable_blocking = false;
    bool sample_number_is_frame = true;
    std::uint64_t number = 0;
    std::uint64_t first_sample = 0;
    std::uint32_t block_size = 0;
    std::uint32_t sample_rate = 0;
    std::uint8_t channels = 0;
    std::uint8_t bits_per_sample = 0;
    std::uint8_t header_crc8 = 0;
    std::uint16_t crc16 = 0;
};

struct AuditOptions {
    bool validate_frames = true;
    bool enforce_streaminfo_consistency = true;
    bool enforce_frame_sequence = true;
    std::uint64_t max_picture_pixels = 100000000ULL;
    std::size_t max_metadata_blocks = 1000000;
    std::size_t max_frames = 10000000;
};

struct AuditReport {
    Status status = Status::Ok;
    std::size_t error_offset = 0;
    std::string error_message;
    StreamInfo stream_info;
    std::vector<MetadataBlockInfo> metadata_blocks;
    std::vector<SeekPoint> seek_points;
    std::vector<FrameInfo> frames;
    std::size_t metadata_end_offset = 0;
    std::size_t audio_offset = 0;
    std::uint64_t audio_bytes = 0;

    bool ok() const noexcept { return status == Status::Ok; }
};

std::uint8_t crc8(const std::uint8_t* data, std::size_t size) noexcept;
std::uint16_t crc16(const std::uint8_t* data, std::size_t size) noexcept;

AuditReport audit_flac(const std::uint8_t* data, std::size_t size,
                       const AuditOptions& options = AuditOptions{});

AuditReport audit_flac(const std::vector<std::uint8_t>& data,
                       const AuditOptions& options = AuditOptions{});

bool validate_flac(const std::uint8_t* data, std::size_t size,
                   const AuditOptions& options = AuditOptions{});

bool validate_flac(const std::vector<std::uint8_t>& data,
                   const AuditOptions& options = AuditOptions{});

}  // namespace flac_audit

#endif  // FLAC_AUDIT_FLAC_AUDIT_H
