#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace nitf {

enum class SegmentKind : std::uint8_t {
    Image = 0,
    Graphic = 1,
    Text = 2,
    DataExtension = 3,
    ReservedExtension = 4
};

enum class EventKind : std::uint8_t {
    StreamStart,
    DocumentStart,
    FileHeader,
    DirectoryEntry,
    SegmentStart,
    Tre,
    Data,
    SegmentEnd,
    DocumentEnd,
    Error,
    Recovery,
    StreamEnd
};

enum class ErrorCode : std::uint16_t {
    InvalidMagic = 1,
    InvalidVersion,
    NonNumericField,
    LengthConflict,
    TreLengthOutOfRange,
    TreFormat,
    Truncated,
    InvalidSegmentMarker,
    TrailingData,
    UnsupportedStreamState
};

enum class FinishOutcome : std::uint8_t {
    Empty,
    Complete,
    ZeroImage,
    Truncated,
    Recovered,
    Failed
};

const char* to_string(SegmentKind kind) noexcept;
const char* to_string(EventKind kind) noexcept;
const char* to_string(ErrorCode code) noexcept;
const char* to_string(FinishOutcome outcome) noexcept;

struct ParseError {
    ErrorCode code = ErrorCode::UnsupportedStreamState;
    std::uint64_t offset = 0;
    std::uint64_t field_end = 0;
    std::uint64_t expected = 0;
    std::uint64_t actual = 0;
    std::string message;
};

struct FileHeaderInfo {
    std::string profile;
    std::string version;
    std::string standard_type;
    std::string station_id;
    std::string file_time;
    std::string title;
    std::string originator_name;
    std::string originator_phone;
    std::uint64_t file_length = 0;
    std::uint64_t header_length = 0;
    std::array<std::uint32_t, 5> counts{};
    std::uint32_t reserved_count_x = 0;
};

struct DirectoryEntryInfo {
    SegmentKind kind = SegmentKind::Image;
    std::uint32_t index = 0;
    std::uint64_t header_offset = 0;
    std::uint64_t header_length = 0;
    std::uint64_t data_offset = 0;
    std::uint64_t data_length = 0;
};

struct SegmentInfo {
    SegmentKind kind = SegmentKind::Image;
    std::uint32_t index = 0;
    std::uint64_t header_offset = 0;
    std::uint64_t header_length = 0;
    std::uint64_t data_offset = 0;
    std::uint64_t data_length = 0;
    std::string marker;
    std::string identifier;
    std::string des_id;
};

struct TreInfo {
    std::string location;
    SegmentKind segment_kind = SegmentKind::Image;
    std::uint32_t segment_index = 0;
    std::string tag;
    std::uint64_t tag_offset = 0;
    std::uint64_t length_offset = 0;
    std::uint64_t payload_offset = 0;
    std::uint32_t length = 0;
    std::span<const std::byte> payload;
};

struct DataInfo {
    SegmentKind kind = SegmentKind::Image;
    std::uint32_t segment_index = 0;
    std::uint64_t segment_offset = 0;
    std::uint64_t global_offset = 0;
    std::span<const std::byte> bytes;
    bool last = false;
};

struct RecoveryInfo {
    std::uint64_t offset = 0;
    ErrorCode previous_code = ErrorCode::UnsupportedStreamState;
    std::string message;
};

struct Event {
    EventKind kind = EventKind::StreamStart;
    std::uint64_t offset = 0;
    FileHeaderInfo file_header;
    DirectoryEntryInfo directory;
    SegmentInfo segment;
    TreInfo tre;
    DataInfo data;
    ParseError error;
    RecoveryInfo recovery;
};

using EventHandler = std::function<void(const Event&)>;

struct Options {
    std::size_t data_block_size = 64U * 1024U;
    std::size_t max_header_bytes = 1U * 1024U * 1024U + 1024U;
    bool parse_overflow_tres = true;
    bool resync_after_error = true;
};

struct DecodeStats {
    std::uint64_t bytes_fed = 0;
    std::uint32_t documents = 0;
    std::uint32_t segments[5] = {};
    std::uint64_t tre_count = 0;
    std::uint64_t data_bytes = 0;
    std::uint32_t error_count = 0;
    std::uint32_t recovery_count = 0;
    FinishOutcome outcome = FinishOutcome::Empty;
};

class Decoder {
public:
    Decoder(EventHandler handler, Options options = {});
    ~Decoder();

    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    void feed(std::span<const std::byte> chunk);
    DecodeStats finish();
    const DecodeStats& stats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nitf
