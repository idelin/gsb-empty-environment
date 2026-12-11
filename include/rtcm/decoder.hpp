#ifndef RTCM_DECODER_HPP
#define RTCM_DECODER_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <variant>

namespace rtcm {

inline constexpr std::uint8_t kPreamble = 0xD3;
inline constexpr std::size_t kMaxFrameBytes = 1029;
inline constexpr std::size_t kMaxMsmSatellites = 64;
inline constexpr std::size_t kMaxMsmCells = 64;
inline constexpr std::size_t kMaxLegacySatellites = 32;

std::uint32_t crc24q(std::span<const std::uint8_t> bytes) noexcept;

enum class EventKind : std::uint8_t {
  EmptyStream,
  Message,
  ZeroLengthFrame,
  TruncatedFrame,
  ReservedBitsNonZero,
  CrcMismatch,
  FieldOutOfBounds,
};

enum class MessageKind : std::uint8_t {
  Unknown,
  StationCoordinates,
  LegacyObservations,
  MsmObservations,
};

enum class Constellation : std::uint8_t {
  Unknown,
  Gps,
  Glonass,
  Galileo,
  Sbas,
  Qzss,
  BeiDou,
  NavIc,
};

struct UnknownSummary {
  std::uint16_t message_number = 0;
  std::uint16_t payload_length = 0;
  std::uint32_t crc = 0;
  std::uint8_t prefix_length = 0;
  std::array<std::uint8_t, 16> payload_prefix{};

  friend bool operator==(const UnknownSummary&,
                         const UnknownSummary&) = default;
};

struct StationCoordinates {
  std::uint16_t message_number = 0;
  std::uint16_t station_id = 0;
  std::uint8_t itrf_realization_year = 0;
  bool gps_indicator = false;
  bool glonass_indicator = false;
  bool galileo_indicator = false;
  bool reference_station_indicator = false;
  bool single_receiver_oscillator = false;
  std::int64_t ecef_x_raw = 0;
  std::int64_t ecef_y_raw = 0;
  std::int64_t ecef_z_raw = 0;
  double ecef_x_m = 0.0;
  double ecef_y_m = 0.0;
  double ecef_z_m = 0.0;
  bool has_antenna_height = false;
  std::uint16_t antenna_height_raw = 0;
  double antenna_height_m = 0.0;

  friend bool operator==(const StationCoordinates&,
                         const StationCoordinates&) = default;
};

struct LegacyObservation {
  std::uint8_t satellite_id = 0;
  std::uint8_t l1_code_indicator = 0;
  std::uint8_t l2_code_indicator = 0;
  std::uint8_t frequency_channel = 0;
  std::uint32_t l1_pseudorange_raw = 0;
  std::int32_t l1_phase_range_delta_raw = 0;
  std::uint8_t l1_lock_time_indicator = 0;
  std::uint8_t l1_pseudorange_ambiguity = 0;
  std::uint8_t l1_cnr_raw = 0;
  std::int32_t l2_pseudorange_delta_raw = 0;
  std::int32_t l2_phase_range_delta_raw = 0;
  std::uint8_t l2_lock_time_indicator = 0;
  std::uint8_t l2_pseudorange_ambiguity = 0;
  std::uint8_t l2_cnr_raw = 0;
  double l1_pseudorange_m = 0.0;
  double l1_phase_range_delta_m = 0.0;
  double l2_pseudorange_delta_m = 0.0;
  double l2_phase_range_delta_m = 0.0;
  double l1_cnr_db_hz = 0.0;
  double l2_cnr_db_hz = 0.0;

  friend bool operator==(const LegacyObservation&,
                         const LegacyObservation&) = default;
};

struct LegacyObservations {
  std::uint16_t message_number = 0;
  bool glonass = false;
  std::uint16_t station_id = 0;
  std::uint32_t epoch_raw = 0;
  bool synchronous_gnss = false;
  bool divergence_free_smoothing = false;
  std::uint8_t smoothing_interval = 0;
  std::uint8_t satellite_count = 0;
  std::array<LegacyObservation, kMaxLegacySatellites> satellites{};

  friend bool operator==(const LegacyObservations&,
                         const LegacyObservations&) = default;
};

struct MsmSatellite {
  std::uint8_t satellite_id = 0;
  std::uint8_t mask_bit = 0;
  std::uint8_t rough_range_integer_raw = 0;
  std::uint8_t extended_info_raw = 0;
  std::uint16_t rough_range_modulo_raw = 0;
  std::int16_t rough_phase_rate_raw = 0;
  double rough_range_ms = 0.0;
  double rough_phase_rate_m_s = 0.0;

  friend bool operator==(const MsmSatellite&,
                         const MsmSatellite&) = default;
};

struct MsmCell {
  std::uint8_t satellite_index = 0;
  std::uint8_t satellite_id = 0;
  std::uint8_t signal_id = 0;
  std::uint8_t cell_index = 0;
  std::int32_t fine_pseudorange_raw = 0;
  std::int32_t fine_phase_range_raw = 0;
  std::uint16_t lock_time_indicator_raw = 0;
  bool half_cycle_ambiguity = false;
  std::uint16_t cnr_raw = 0;
  std::int16_t fine_phase_rate_raw = 0;
  bool pseudorange_valid = false;
  bool phase_valid = false;
  bool phase_rate_valid = false;
  double pseudorange_m = 0.0;
  double phase_range_m = 0.0;
  double cnr_db_hz = 0.0;
  double phase_rate_m_s = 0.0;

  friend bool operator==(const MsmCell&, const MsmCell&) = default;
};

struct MsmObservations {
  std::uint16_t message_number = 0;
  Constellation constellation = Constellation::Unknown;
  std::uint8_t msm_type = 0;
  std::uint16_t station_id = 0;
  std::uint32_t epoch_raw = 0;
  bool multiple_message = false;
  std::uint8_t iods = 0;
  std::uint8_t clock_steering = 0;
  std::uint8_t external_clock = 0;
  bool divergence_free_smoothing = false;
  std::uint8_t smoothing_interval = 0;
  std::uint64_t satellite_mask = 0;
  std::uint32_t signal_mask = 0;
  // Raw cell-mask bits, MSB first, exactly as transmitted. Width is
  // satellite_count * signal_count (0..64).
  std::uint64_t cell_mask = 0;
  std::uint8_t cell_mask_width = 0;
  std::uint8_t satellite_count = 0;
  std::uint8_t signal_count = 0;
  std::uint8_t cell_count = 0;
  std::array<MsmSatellite, kMaxMsmSatellites> satellites{};
  std::array<MsmCell, kMaxMsmCells> cells{};

  friend bool operator==(const MsmObservations&,
                         const MsmObservations&) = default;
};

using MessageData =
    std::variant<std::monostate, UnknownSummary, StationCoordinates,
                 LegacyObservations, MsmObservations>;

struct Event {
  EventKind kind = EventKind::Message;
  MessageKind message_kind = MessageKind::Unknown;
  std::uint16_t message_number = 0;

  // Absolute byte and bit offsets are zero-based from the first fed byte.
  // Bit numbering is MSB-first within each byte.
  std::uint64_t offset = 0;
  std::uint64_t bit_offset = 0;
  std::uint64_t frame_offset = 0;
  std::uint16_t payload_length = 0;
  std::uint32_t frame_crc = 0;

  std::uint32_t expected_crc = 0;
  std::uint32_t actual_crc = 0;
  std::uint32_t field_relative_bit = 0;
  std::uint32_t required_bits = 0;
  std::uint32_t available_bits = 0;
  std::uint32_t bytes_received = 0;
  std::uint32_t required_bytes = 0;
  std::string_view field{};

  MessageData data{};

  friend bool operator==(const Event&, const Event&) = default;
};

struct Stats {
  std::uint64_t bytes_fed = 0;
  std::uint64_t frames_crc_valid = 0;
  std::uint64_t messages = 0;
  std::uint64_t unknown_messages = 0;
  std::uint64_t zero_length_frames = 0;
  std::uint64_t reserved_errors = 0;
  std::uint64_t crc_errors = 0;
  std::uint64_t field_errors = 0;
  std::uint64_t truncated_frames = 0;

  friend bool operator==(const Stats&, const Stats&) = default;
};

class Decoder {
 public:
  using Sink = std::function<void(const Event&)>;

  explicit Decoder(Sink sink = {});

  // Feed an arbitrary byte chunk. No reference is retained.
  void feed(std::span<const std::uint8_t> bytes);
  void feed(const std::uint8_t* bytes, std::size_t size);

  // Finalize the stream. Emits EmptyStream or TruncatedFrame when applicable.
  // Calling finish() again is harmless.
  void finish();

  // Clears all parser state and statistics. The sink is retained.
  void reset();

  [[nodiscard]] const Stats& stats() const noexcept { return stats_; }
  [[nodiscard]] bool finished() const noexcept { return finished_; }

  // Exposed for deterministic memory budgeting/inspection.
  [[nodiscard]] std::size_t buffered_bytes() const noexcept { return size_; }
  static constexpr std::size_t max_buffered_bytes() noexcept {
    return kMaxFrameBytes;
  }

 private:
  enum class State : std::uint8_t { Scanning, Incomplete };

  void drain(bool final);
  void compact();
  void emit(const Event& event);
  void emit_reserved(std::uint64_t frame_offset, std::uint32_t payload_bit,
                     std::uint32_t frame_payload_length, const char* field);
  void emit_reserved_payload(std::uint64_t frame_offset,
                             std::uint32_t payload_bit,
                             std::uint32_t frame_payload_length,
                             std::string_view field);
  void emit_crc_mismatch(std::uint64_t frame_offset,
                         std::uint32_t payload_length, std::uint32_t expected,
                         std::uint32_t actual);
  void emit_field_error(std::uint64_t frame_offset,
                        std::uint32_t payload_length,
                        std::uint32_t field_payload_bit, std::uint32_t required,
                        std::uint32_t available, const char* field);
  void emit_truncated(std::uint64_t frame_offset,
                      std::uint32_t bytes_received,
                      std::uint32_t required_bytes);
  bool decode_payload(std::uint64_t frame_offset, std::uint16_t payload_length,
                      const std::uint8_t* payload, std::uint32_t crc);

  Sink sink_;
  Stats stats_{};
  bool finished_ = false;
  bool emitted_empty_stream_ = false;
  State state_ = State::Scanning;

  // The eight extra bytes make the unaligned 64-bit bit-reader safe.
  std::array<std::uint8_t, kMaxFrameBytes + 8> buffer_{};
  std::size_t size_ = 0;
  std::size_t scan_ = 0;
  std::uint64_t buffer_base_ = 0;
};

[[nodiscard]] std::string_view to_string(EventKind kind) noexcept;
[[nodiscard]] std::string_view to_string(MessageKind kind) noexcept;
[[nodiscard]] std::string_view to_string(Constellation constellation) noexcept;

}  // namespace rtcm

#endif
