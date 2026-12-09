#ifndef LAS14_STREAM_HPP
#define LAS14_STREAM_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace las14 {

inline constexpr std::uint32_t kPublicHeaderSize = 375;
inline constexpr std::size_t kVlrHeaderSize = 54;
inline constexpr std::size_t kEvlrHeaderSize = 60;
inline constexpr std::array<std::uint8_t, 4> kLasMagic = {
    static_cast<std::uint8_t>('L'),
    static_cast<std::uint8_t>('A'),
    static_cast<std::uint8_t>('S'),
    static_cast<std::uint8_t>('F')};

enum class ErrorCode {
  None,
  Truncated,
  InvalidMagic,
  UnsupportedVersion,
  UnsupportedPointFormat,
  InvalidHeader,
  LengthOutOfRange,
  OffsetConflict,
  PointCountConflict,
  UnexpectedTrailingData,
  InvalidArgument
};

const char* error_code_name(ErrorCode code) noexcept;

struct ParseError {
  std::uint64_t offset = 0;
  ErrorCode code = ErrorCode::None;
  std::string message;
};

struct ByteView {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;
};

struct PublicHeader {
  std::array<std::uint8_t, 4> signature{};
  std::uint16_t file_source_id = 0;
  std::uint16_t global_encoding = 0;
  std::uint32_t project_guid_data_1 = 0;
  std::array<std::uint8_t, 2> project_guid_data_2{};
  std::array<std::uint8_t, 2> project_guid_data_3{};
  std::array<std::uint8_t, 8> project_guid_data_4{};
  std::uint8_t version_major = 1;
  std::uint8_t version_minor = 4;
  std::array<std::uint8_t, 32> system_identifier{};
  std::array<std::uint8_t, 32> generating_software{};
  std::uint16_t file_day_of_year = 0;
  std::uint16_t file_year = 0;
  std::uint16_t header_size = kPublicHeaderSize;
  std::uint32_t point_data_offset = 0;
  std::uint32_t vlr_count = 0;
  std::uint8_t point_format_raw = 0;
  std::uint8_t point_format = 0;
  std::uint16_t point_record_length = 0;
  std::uint32_t legacy_point_count = 0;
  std::array<std::uint32_t, 5> legacy_return_counts{};
  double x_scale = 0.0;
  double y_scale = 0.0;
  double z_scale = 0.0;
  double x_offset = 0.0;
  double y_offset = 0.0;
  double z_offset = 0.0;
  double max_x = 0.0;
  double min_x = 0.0;
  double max_y = 0.0;
  double min_y = 0.0;
  double max_z = 0.0;
  double min_z = 0.0;
  std::uint64_t waveform_data_offset = 0;
  std::uint64_t evlr_start = 0;
  std::uint32_t evlr_count = 0;
  std::uint64_t point_count = 0;
  std::array<std::uint64_t, 15> return_counts{};
  std::array<std::uint8_t, kPublicHeaderSize> raw{};

  std::string system_identifier_text() const;
  std::string generating_software_text() const;
};

struct RecordInfo {
  bool extended = false;
  std::uint64_t offset = 0;
  std::uint16_t reserved = 0;
  std::array<std::uint8_t, 16> user_id{};
  std::uint16_t record_id = 0;
  std::uint64_t data_length = 0;
  std::array<std::uint8_t, 32> description{};
  std::size_t header_size = kVlrHeaderSize;

  std::string user_id_text() const;
  std::string description_text() const;
};

struct WaveformInfo {
  std::uint8_t descriptor_index = 0;
  std::uint64_t data_offset = 0;
  std::uint32_t packet_size = 0;
  float return_location = 0.0F;
  float x_t = 0.0F;
  float y_t = 0.0F;
  float z_t = 0.0F;
};

struct Point {
  std::uint64_t index = 0;
  std::uint64_t offset = 0;
  std::uint64_t raw_chunk_offset = 0;

  std::int32_t raw_x = 0;
  std::int32_t raw_y = 0;
  std::int32_t raw_z = 0;
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;

  std::uint16_t intensity = 0;
  std::uint8_t return_number = 0;
  std::uint8_t number_of_returns = 0;
  std::uint8_t scan_direction_flag = 0;
  std::uint8_t edge_of_flight_line = 0;
  std::uint8_t classification = 0;
  std::uint8_t classification_flags_raw = 0;
  bool synthetic = false;
  bool key_point = false;
  bool withheld = false;
  bool overlap = false;
  std::uint8_t scanner_channel = 0;
  std::int16_t scan_angle_raw = 0;
  double scan_angle_degrees = 0.0;
  std::uint8_t user_data = 0;
  std::uint16_t point_source_id = 0;

  bool has_gps_time = false;
  double gps_time = 0.0;
  bool has_rgb = false;
  std::uint16_t red = 0;
  std::uint16_t green = 0;
  std::uint16_t blue = 0;
  bool has_near_infrared = false;
  std::uint16_t near_infrared = 0;
  bool has_waveform = false;
  WaveformInfo waveform{};

  std::uint8_t point_format = 0;
  std::uint16_t record_length = 0;
  std::uint16_t canonical_record_length = 0;
  std::uint16_t custom_extra_size = 0;
};

struct PointChunk {
  std::uint64_t first_index = 0;
  std::vector<Point> points;
  std::vector<std::uint8_t> raw_records;
};

struct Options {
  std::size_t points_per_chunk = 512;
  std::size_t max_chunk_raw_bytes = 1U << 20;
  std::size_t data_block_size = 1U << 16;
  bool include_raw_records = true;
};

class EventHandler {
 public:
  virtual ~EventHandler() = default;

  virtual void on_header(const PublicHeader& header) { (void)header; }
  virtual void on_vlr_start(const RecordInfo& record) { (void)record; }
  virtual void on_vlr_data(std::uint64_t record_offset,
                           std::uint64_t data_offset,
                           ByteView data) {
    (void)record_offset;
    (void)data_offset;
    (void)data;
  }
  virtual void on_vlr_end(const RecordInfo& record) { (void)record; }
  virtual void on_point_chunk(const PointChunk& chunk) { (void)chunk; }
  virtual void on_evlr_start(const RecordInfo& record) { (void)record; }
  virtual void on_evlr_data(std::uint64_t record_offset,
                            std::uint64_t data_offset,
                            ByteView data) {
    (void)record_offset;
    (void)data_offset;
    (void)data;
  }
  virtual void on_evlr_end(const RecordInfo& record) { (void)record; }
  virtual void on_complete(std::uint64_t total_bytes,
                           std::uint64_t point_count) {
    (void)total_bytes;
    (void)point_count;
  }
};

class LasStreamParser {
 public:
  LasStreamParser(EventHandler& handler, Options options = {});

  bool feed(const void* data, std::size_t size);
  bool feed(ByteView view);
  bool finish();

  bool failed() const noexcept { return failed_; }
  bool complete() const noexcept { return state_ == State::Done; }
  const ParseError& error() const noexcept { return error_; }
  std::uint64_t bytes_seen() const noexcept { return position_; }
  std::uint64_t points_emitted() const noexcept { return point_index_; }
  std::uint32_t pre_vlr_records_seen() const noexcept { return vlr_seen_; }
  std::uint32_t evlr_records_seen() const noexcept { return evlr_seen_; }

 private:
  struct Cursor {
    const std::uint8_t* ptr = nullptr;
    std::size_t length = 0;
    std::uint64_t offset = 0;
  };

  enum class State {
    Header,
    PreVlrHeader,
    PreVlrData,
    Points,
    EvlrHeader,
    EvlrData,
    Done
  };

  bool fail(std::uint64_t offset, ErrorCode code, std::string message);
  bool fail(std::uint64_t offset, ErrorCode code, const char* message);
  void process_header(Cursor& cursor);
  bool parse_header();
  void begin_pre_vlr(Cursor& cursor);
  void begin_evlr(Cursor& cursor);
  void process_record_header(Cursor& cursor, bool extended);
  void parse_record_header(Cursor& cursor, bool extended);
  void process_payload(Cursor& cursor, bool extended);
  void emit_data_block(bool extended);
  void finish_record(Cursor& cursor, bool extended);
  void start_point_section(Cursor& cursor);
  void process_points(Cursor& cursor);
  void complete_point_section(Cursor& cursor);
  void decode_point_record(const std::uint8_t* record,
                           std::uint64_t index,
                           std::uint64_t offset);
  void flush_point_chunk();
  void emit_complete();

  EventHandler& handler_;
  Options options_;
  std::size_t batch_point_limit_;
  std::size_t batch_raw_limit_;
  std::size_t data_block_capacity_;

  State state_ = State::Header;
  bool failed_ = false;
  bool complete_event_sent_ = false;
  std::uint64_t position_ = 0;
  ParseError error_;

  std::vector<std::uint8_t> header_bytes_;
  std::size_t header_received_ = 0;
  PublicHeader header_;

  std::uint32_t vlr_seen_ = 0;
  std::uint32_t evlr_seen_ = 0;
  RecordInfo current_record_;
  std::uint64_t record_start_ = 0;
  std::uint64_t payload_start_ = 0;
  std::uint64_t payload_remaining_ = 0;
  std::uint64_t payload_emitted_ = 0;
  std::array<std::uint8_t, kEvlrHeaderSize> fixed_header_{};
  std::size_t fixed_header_length_ = 0;
  std::size_t fixed_header_target_ = 0;

  std::vector<std::uint8_t> point_record_;
  std::size_t point_record_received_ = 0;
  std::uint64_t point_record_start_ = 0;
  std::uint64_t point_index_ = 0;
  PointChunk point_chunk_;

  std::vector<std::uint8_t> data_block_;
  std::size_t data_block_length_ = 0;
};

}  // namespace las14

#endif
