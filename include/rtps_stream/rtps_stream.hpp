#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace rtps_stream {

inline constexpr std::uint32_t kRtpsMagic = 0x5350'5452U;  // "RTPS" in wire order
inline constexpr std::size_t kRtpsHeaderSize = 20;
inline constexpr std::size_t kSubmessageHeaderSize = 4;
inline constexpr std::uint16_t kParameterIdPad = 0x0000;
inline constexpr std::uint16_t kParameterIdSentinel = 0x0001;

inline constexpr std::uint8_t kFlagEndian = 0x01U;
inline constexpr std::uint8_t kDataFlagInlineQos = 0x02U;
inline constexpr std::uint8_t kDataFlagPayload = 0x04U;
inline constexpr std::uint8_t kDataFlagKey = 0x08U;
inline constexpr std::uint8_t kDataFlagNonStandard = 0x10U;
inline constexpr std::uint8_t kHeartbeatFlagFinal = 0x02U;
inline constexpr std::uint8_t kAckNackFlagFinal = 0x02U;

enum class SubmessageKind : std::uint8_t {
    Pad = 0x01,
    AckNack = 0x06,
    Heartbeat = 0x07,
    Gap = 0x08,
    InfoTs = 0x09,
    InfoDst = 0x0e,
    Data = 0x15,
    DataFrag = 0x16,
    Unknown = 0xff,
};

const char* toString(SubmessageKind kind) noexcept;

enum class ErrorCode : std::uint8_t {
    None = 0,
    InvalidMagic,
    TruncatedHeader,
    TruncatedSubmessageHeader,
    TruncatedSubmessageBody,
    BadLengthAlignment,
    SubmessageOutOfRange,
    InvalidFixedLength,
    InvalidParameterList,
    InvalidAckNackBitmap,
};

const char* toString(ErrorCode code) noexcept;

enum class FinishStatus : std::uint8_t {
    EmptyStream,
    EmptyFrame,
    Complete,
    CompleteWithErrors,
    Truncated,
    Malformed,
};

const char* toString(FinishStatus status) noexcept;

struct DecodeError {
    ErrorCode code = ErrorCode::None;

    // Offset of the structure/field that violated the wire rule.
    std::uint64_t offset = 0;

    // Exclusive end or next expected position when a range is involved.
    std::uint64_t end_offset = 0;

    std::uint64_t expected = 0;
    std::uint64_t actual = 0;
    std::string message;
};

struct HeaderEvent {
    std::uint64_t offset = 0;
    std::uint8_t major_version = 0;
    std::uint8_t minor_version = 0;
    std::array<std::uint8_t, 2> vendor_id{};
    std::array<std::uint8_t, 12> guid_prefix{};
    bool rtps_2_5 = false;
};

struct SubmessageEvent {
    std::uint64_t offset = 0;
    std::uint64_t length_offset = 0;
    std::uint64_t body_offset = 0;
    std::uint64_t end_offset = 0;
    std::uint8_t id = 0;
    std::uint8_t flags = 0;
    std::uint16_t length = 0;
    SubmessageKind kind = SubmessageKind::Unknown;
    bool little_endian = true;
};

struct DataInfo {
    SubmessageKind kind = SubmessageKind::Data;
    std::uint64_t submessage_offset = 0;
    std::uint8_t flags = 0;
    bool little_endian = true;

    std::uint16_t extra_flags = 0;
    std::uint16_t octets_to_inline_qos = 0;
    std::array<std::uint8_t, 4> reader_id{};
    std::array<std::uint8_t, 4> writer_id{};
    std::uint64_t writer_sequence_number = 0;

    std::uint32_t fragment_starting_number = 0;
    std::uint16_t fragments_in_submessage = 0;
    std::uint16_t fragment_size = 0;
    std::uint32_t sample_size = 0;

    bool inline_qos_present = false;
    bool payload_flag = false;
    bool key_flag = false;
    std::uint64_t qos_boundary_offset = 0;
};

struct ParameterEvent {
    std::uint64_t offset = 0;
    std::uint64_t value_offset = 0;
    std::uint16_t id = 0;
    std::uint16_t length = 0;
    bool sentinel = false;
    bool pad = false;
};

struct ByteChunkEvent {
    const std::byte* data = nullptr;
    std::size_t size = 0;
    std::uint64_t offset = 0;
    bool last = false;
};

struct PayloadInfo {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    bool is_data_fragment = false;
};

struct ControlInfo {
    SubmessageKind kind = SubmessageKind::Unknown;
    std::array<std::uint8_t, 4> reader_id{};
    std::array<std::uint8_t, 4> writer_id{};

    // HEARTBEAT/GAP endpoints, ACKNACK bitmap base.
    std::uint64_t first_sequence = 0;
    std::uint64_t second_sequence = 0;
    std::int32_t count = 0;

    bool timestamp_present = false;
    std::int32_t timestamp_seconds = 0;
    // NTP-style fractional seconds, in units of 2^-32 seconds.
    std::uint32_t timestamp_fraction = 0;

    std::array<std::uint8_t, 12> guid_prefix{};

    std::uint32_t bitmap_num_bits = 0;
    const std::uint8_t* bitmap_data = nullptr;
    std::size_t bitmap_size = 0;
};

struct SubmessageEndEvent {
    std::uint64_t offset = 0;
    std::uint64_t end_offset = 0;
    std::uint64_t body_length = 0;
};

struct RecoveryEvent {
    std::uint64_t magic_offset = 0;
    std::uint64_t previous_error_offset = 0;
    std::uint32_t recovery_index = 0;
};

struct FinishReport {
    FinishStatus status = FinishStatus::EmptyStream;
    std::uint64_t total_bytes = 0;
    std::uint64_t frame_count = 0;
    std::uint64_t submessage_count = 0;
    std::uint64_t parameter_count = 0;
    std::uint64_t parameter_bytes = 0;
    std::uint64_t payload_bytes = 0;
    std::uint64_t skipped_bytes = 0;
    std::uint32_t error_count = 0;
    std::uint32_t recovery_count = 0;
    std::optional<DecodeError> last_error;
};

// All callbacks are invoked synchronously from feed()/finish(). Byte spans in
// chunk events remain valid only for the duration of that callback.
class EventHandler {
public:
    virtual ~EventHandler() = default;

    virtual void on_header(const HeaderEvent&) {}
    virtual void on_submessage_start(const SubmessageEvent&) {}
    virtual void on_control(const ControlInfo&) {}
    virtual void on_data_start(const DataInfo&) {}
    virtual void on_parameter(const ParameterEvent&) {}
    virtual void on_parameter_data(const ByteChunkEvent&) {}
    virtual void on_payload_start(const PayloadInfo&) {}
    virtual void on_payload_data(const ByteChunkEvent&) {}
    virtual void on_submessage_end(const SubmessageEndEvent&) {}
    virtual void on_error(const DecodeError&) {}
    virtual void on_recovery(const RecoveryEvent&) {}
};

class Decoder {
public:
    explicit Decoder(EventHandler& handler);
    ~Decoder();

    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    // Feeds an arbitrary chunk. Chunk boundaries have no protocol meaning.
    void feed(std::span<const std::byte> chunk);
    void feed(const void* data, std::size_t size);

    // Flushes end-of-stream checks and returns the aggregate report.
    FinishReport finish();

    const FinishReport& report() const noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

// Convenience one-shot entry point. The handler receives zero-copy spans into
// the supplied stream only during each call.
FinishReport decode_stream(std::span<const std::byte> stream, EventHandler& handler);

}  // namespace rtps_stream
