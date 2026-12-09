#include "las14/las_stream.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

namespace las14 {

const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::None:
      return "none";
    case ErrorCode::Truncated:
      return "truncated";
    case ErrorCode::InvalidMagic:
      return "invalid_magic";
    case ErrorCode::UnsupportedVersion:
      return "unsupported_version";
    case ErrorCode::UnsupportedPointFormat:
      return "unsupported_point_format";
    case ErrorCode::InvalidHeader:
      return "invalid_header";
    case ErrorCode::LengthOutOfRange:
      return "length_out_of_range";
    case ErrorCode::OffsetConflict:
      return "offset_conflict";
    case ErrorCode::PointCountConflict:
      return "point_count_conflict";
    case ErrorCode::UnexpectedTrailingData:
      return "unexpected_trailing_data";
    case ErrorCode::InvalidArgument:
      return "invalid_argument";
  }
  return "unknown";
}

std::string PublicHeader::system_identifier_text() const {
  std::size_t length = 0;
  while (length < system_identifier.size() &&
         system_identifier[length] != 0) {
    ++length;
  }
  return std::string(reinterpret_cast<const char*>(system_identifier.data()),
                     length);
}

std::string PublicHeader::generating_software_text() const {
  std::size_t length = 0;
  while (length < generating_software.size() &&
         generating_software[length] != 0) {
    ++length;
  }
  return std::string(
      reinterpret_cast<const char*>(generating_software.data()), length);
}

std::string RecordInfo::user_id_text() const {
  std::size_t length = 0;
  while (length < user_id.size() && user_id[length] != 0) {
    ++length;
  }
  return std::string(reinterpret_cast<const char*>(user_id.data()), length);
}

std::string RecordInfo::description_text() const {
  std::size_t length = 0;
  while (length < description.size() && description[length] != 0) {
    ++length;
  }
  return std::string(reinterpret_cast<const char*>(description.data()), length);
}

namespace {

std::uint16_t read_u16_le(const std::uint8_t* pointer) {
  return static_cast<std::uint16_t>(pointer[0]) |
         (static_cast<std::uint16_t>(pointer[1]) << 8);
}

std::uint32_t read_u32_le(const std::uint8_t* pointer) {
  return static_cast<std::uint32_t>(pointer[0]) |
         (static_cast<std::uint32_t>(pointer[1]) << 8) |
         (static_cast<std::uint32_t>(pointer[2]) << 16) |
         (static_cast<std::uint32_t>(pointer[3]) << 24);
}

std::uint64_t read_u64_le(const std::uint8_t* pointer) {
  std::uint64_t value = 0;
  for (std::size_t index = 0; index < 8; ++index) {
    value |= static_cast<std::uint64_t>(pointer[index]) << (8 * index);
  }
  return value;
}

std::int32_t read_i32_le(const std::uint8_t* pointer) {
  return static_cast<std::int32_t>(read_u32_le(pointer));
}

std::int16_t read_i16_le(const std::uint8_t* pointer) {
  return static_cast<std::int16_t>(read_u16_le(pointer));
}

float read_f32_le(const std::uint8_t* pointer) {
  const std::uint32_t bits = read_u32_le(pointer);
  float value = 0.0F;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

double read_f64_le(const std::uint8_t* pointer) {
  const std::uint64_t bits = read_u64_le(pointer);
  double value = 0.0;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

std::uint16_t canonical_record_length(std::uint8_t format) {
  switch (format) {
    case 0:
      return 20;
    case 1:
      return 28;
    case 2:
      return 26;
    case 3:
      return 34;
    case 4:
      return 57;
    case 5:
      return 63;
    case 6:
      return 30;
    case 7:
      return 36;
    case 8:
      return 38;
    case 9:
      return 59;
    case 10:
      return 67;
    default:
      return 0;
  }
}

void decode_waveform(const std::uint8_t* pointer, WaveformInfo& waveform) {
  waveform.descriptor_index = pointer[0];
  waveform.data_offset = read_u64_le(pointer + 1);
  waveform.packet_size = read_u32_le(pointer + 9);
  waveform.return_location = read_f32_le(pointer + 13);
  waveform.x_t = read_f32_le(pointer + 17);
  waveform.y_t = read_f32_le(pointer + 21);
  waveform.z_t = read_f32_le(pointer + 25);
}

}  // namespace

LasStreamParser::LasStreamParser(EventHandler& handler, Options options)
    : handler_(handler),
      options_(std::move(options)),
      batch_point_limit_(std::clamp(options_.points_per_chunk,
                                     std::size_t{1},
                                     std::size_t{1024})),
      batch_raw_limit_(std::clamp(options_.max_chunk_raw_bytes,
                                   std::size_t{4096},
                                   std::size_t{4U * 1024U * 1024U})),
      data_block_capacity_(std::clamp(options_.data_block_size,
                                      std::size_t{4096},
                                      std::size_t{1U << 20})) {
  header_bytes_.assign(kPublicHeaderSize, 0);
  data_block_.resize(data_block_capacity_);
  point_chunk_.points.reserve(batch_point_limit_);
  if (options_.include_raw_records) {
    point_chunk_.raw_records.reserve(
        std::min(batch_raw_limit_, std::size_t{1U << 20}));
  }
}

bool LasStreamParser::feed(const void* data, std::size_t size) {
  if (failed_) {
    return false;
  }
  if (size == 0) {
    return true;
  }
  if (data == nullptr) {
    return fail(position_, ErrorCode::InvalidArgument, "null input buffer");
  }

  Cursor cursor{static_cast<const std::uint8_t*>(data), size, position_};
  while (cursor.length > 0 && !failed_) {
    switch (state_) {
      case State::Header:
        process_header(cursor);
        break;
      case State::PreVlrHeader:
        process_record_header(cursor, false);
        break;
      case State::PreVlrData:
        process_payload(cursor, false);
        break;
      case State::Points:
        process_points(cursor);
        break;
      case State::EvlrHeader:
        process_record_header(cursor, true);
        break;
      case State::EvlrData:
        process_payload(cursor, true);
        break;
      case State::Done:
        fail(cursor.offset, ErrorCode::UnexpectedTrailingData,
             "unexpected bytes after declared LAS sections");
        break;
    }
  }
  position_ = cursor.offset;
  return !failed_;
}

bool LasStreamParser::feed(ByteView view) {
  return feed(view.data, view.size);
}

bool LasStreamParser::finish() {
  if (failed_) {
    return false;
  }
  if (state_ == State::PreVlrData && payload_remaining_ == 0) {
    Cursor cursor{nullptr, 0, position_};
    process_payload(cursor, false);
  } else if (state_ == State::EvlrData && payload_remaining_ == 0) {
    Cursor cursor{nullptr, 0, position_};
    process_payload(cursor, true);
  }
  if (failed_) {
    return false;
  }
  if (state_ == State::Done) {
    emit_complete();
    return true;
  }

  const char* context = "stream ended before parsing completed";
  switch (state_) {
    case State::Header:
      context = "truncated public header";
      break;
    case State::PreVlrHeader:
      context = "truncated variable length record header";
      break;
    case State::PreVlrData:
      context = "truncated variable length record payload";
      break;
    case State::Points:
      context = "truncated point data record";
      break;
    case State::EvlrHeader:
      context = "truncated extended variable length record header";
      break;
    case State::EvlrData:
      context = "truncated extended variable length record payload";
      break;
    case State::Done:
      break;
  }
  return fail(position_, ErrorCode::Truncated, context);
}

bool LasStreamParser::fail(std::uint64_t offset,
                           ErrorCode code,
                           std::string message) {
  error_ = ParseError{offset, code, std::move(message)};
  failed_ = true;
  return false;
}

bool LasStreamParser::fail(std::uint64_t offset,
                           ErrorCode code,
                           const char* message) {
  return fail(offset, code, std::string(message));
}

void LasStreamParser::emit_complete() {
  if (!complete_event_sent_) {
    complete_event_sent_ = true;
    handler_.on_complete(position_, point_index_);
  }
}

void LasStreamParser::process_header(Cursor& cursor) {
  while (cursor.length > 0 && header_received_ < kPublicHeaderSize) {
    const std::size_t take =
        std::min(cursor.length, kPublicHeaderSize - header_received_);

    if (header_received_ < 4) {
      for (std::size_t index = 0;
           index < take && header_received_ + index < 4;
           ++index) {
        const std::uint8_t expected =
            kLasMagic[header_received_ + index];
        if (cursor.ptr[index] != expected) {
          fail(cursor.offset + index, ErrorCode::InvalidMagic,
               "invalid LAS file signature: expected LASF");
          return;
        }
      }
    }

    std::memcpy(header_bytes_.data() + header_received_, cursor.ptr, take);
    cursor.ptr += take;
    cursor.length -= take;
    cursor.offset += take;
    header_received_ += take;
  }

  if (header_received_ != kPublicHeaderSize) {
    return;
  }

  if (!parse_header()) {
    return;
  }

  handler_.on_header(header_);

  if (header_.vlr_count == 0) {
    if (header_.point_data_offset != kPublicHeaderSize) {
      fail(96, ErrorCode::OffsetConflict,
           "Offset to Point Data must equal 375 when we have no VLRs");
      return;
    }
    start_point_section(cursor);
  } else {
    begin_pre_vlr(cursor);
  }
}

bool LasStreamParser::parse_header() {
  const std::uint8_t* p = header_bytes_.data();
  PublicHeader header;

  std::memcpy(header.signature.data(), p, header.signature.size());
  header.file_source_id = read_u16_le(p + 4);
  header.global_encoding = read_u16_le(p + 6);
  header.project_guid_data_1 = read_u32_le(p + 8);
  std::memcpy(header.project_guid_data_2.data(), p + 12, 2);
  std::memcpy(header.project_guid_data_3.data(), p + 14, 2);
  std::memcpy(header.project_guid_data_4.data(), p + 16, 8);
  header.version_major = p[24];
  header.version_minor = p[25];
  std::memcpy(header.system_identifier.data(), p + 26, 32);
  std::memcpy(header.generating_software.data(), p + 58, 32);
  header.file_day_of_year = read_u16_le(p + 90);
  header.file_year = read_u16_le(p + 92);
  header.header_size = read_u16_le(p + 94);
  header.point_data_offset = read_u32_le(p + 96);
  header.vlr_count = read_u32_le(p + 100);
  header.point_format_raw = p[104];
  header.point_format = header.point_format_raw;
  header.point_record_length = read_u16_le(p + 105);
  header.legacy_point_count = read_u32_le(p + 107);
  for (std::size_t index = 0; index < header.legacy_return_counts.size();
       ++index) {
    header.legacy_return_counts[index] = read_u32_le(p + 111 + 4 * index);
  }
  header.x_scale = read_f64_le(p + 131);
  header.y_scale = read_f64_le(p + 139);
  header.z_scale = read_f64_le(p + 147);
  header.x_offset = read_f64_le(p + 155);
  header.y_offset = read_f64_le(p + 163);
  header.z_offset = read_f64_le(p + 171);
  header.max_x = read_f64_le(p + 179);
  header.min_x = read_f64_le(p + 187);
  header.max_y = read_f64_le(p + 195);
  header.min_y = read_f64_le(p + 203);
  header.max_z = read_f64_le(p + 211);
  header.min_z = read_f64_le(p + 219);
  header.waveform_data_offset = read_u64_le(p + 227);
  header.evlr_start = read_u64_le(p + 235);
  header.evlr_count = read_u32_le(p + 243);
  header.point_count = read_u64_le(p + 247);
  for (std::size_t index = 0; index < header.return_counts.size(); ++index) {
    header.return_counts[index] = read_u64_le(p + 255 + 8 * index);
  }
  std::copy(header_bytes_.begin(), header_bytes_.end(), header.raw.begin());

  if (header.version_major != 1) {
    return fail(24, ErrorCode::UnsupportedVersion,
                "unsupported LAS major version; expected 1");
  }
  if (header.version_minor != 4) {
    return fail(25, ErrorCode::UnsupportedVersion,
                "unsupported LAS minor version; expected 4");
  }
  if (header.header_size != kPublicHeaderSize) {
    return fail(94, ErrorCode::InvalidHeader,
                "LAS 1.4 public header size must be 375 bytes");
  }
  if (header.point_data_offset < kPublicHeaderSize) {
    return fail(96, ErrorCode::OffsetConflict,
                "Offset to Point Data precedes the public header");
  }
  if (header.point_format_raw > 10) {
    return fail(104, ErrorCode::UnsupportedPointFormat,
                "point data format must be between 0 and 10");
  }
  const std::uint16_t canonical_length =
      canonical_record_length(header.point_format_raw);
  if (header.point_record_length < canonical_length) {
    return fail(105, ErrorCode::LengthOutOfRange,
                "point record length is shorter than the canonical format");
  }

  const std::uint64_t minimum_point_offset =
      static_cast<std::uint64_t>(kPublicHeaderSize) +
      static_cast<std::uint64_t>(kVlrHeaderSize) * header.vlr_count;
  if (header.point_data_offset < minimum_point_offset) {
    return fail(96, ErrorCode::OffsetConflict,
                "Offset to Point Data cannot contain the declared VLR headers");
  }

  header_ = std::move(header);
  return true;
}

void LasStreamParser::begin_pre_vlr(Cursor& cursor) {
  state_ = State::PreVlrHeader;
  fixed_header_target_ = kVlrHeaderSize;
  fixed_header_length_ = 0;
  record_start_ = cursor.offset;
  current_record_ = RecordInfo{};
  current_record_.extended = false;
  current_record_.header_size = kVlrHeaderSize;
}

void LasStreamParser::begin_evlr(Cursor& cursor) {
  state_ = State::EvlrHeader;
  fixed_header_target_ = kEvlrHeaderSize;
  fixed_header_length_ = 0;
  record_start_ = cursor.offset;
  current_record_ = RecordInfo{};
  current_record_.extended = true;
  current_record_.header_size = kEvlrHeaderSize;
}

void LasStreamParser::process_record_header(Cursor& cursor, bool extended) {
  while (cursor.length > 0 &&
         fixed_header_length_ < fixed_header_target_) {
    const std::size_t take =
        std::min(cursor.length, fixed_header_target_ - fixed_header_length_);
    std::memcpy(fixed_header_.data() + fixed_header_length_, cursor.ptr, take);
    cursor.ptr += take;
    cursor.length -= take;
    cursor.offset += take;
    fixed_header_length_ += take;
  }

  if (fixed_header_length_ == fixed_header_target_) {
    parse_record_header(cursor, extended);
  }
}

void LasStreamParser::parse_record_header(Cursor& cursor, bool extended) {
  const std::uint8_t* p = fixed_header_.data();
  RecordInfo record;
  record.extended = extended;
  record.offset = record_start_;
  record.header_size = fixed_header_target_;
  record.reserved = read_u16_le(p + 0);
  std::memcpy(record.user_id.data(), p + 2, record.user_id.size());
  record.record_id = read_u16_le(p + 18);
  record.data_length =
      extended ? read_u64_le(p + 20) : read_u16_le(p + 20);
  const std::size_t description_offset = extended ? 28 : 22;
  std::memcpy(record.description.data(), p + description_offset,
              record.description.size());
  current_record_ = record;
  payload_start_ = record_start_ + fixed_header_target_;
  payload_remaining_ = record.data_length;
  payload_emitted_ = 0;
  data_block_length_ = 0;

  if (!extended) {
    if (record.data_length >
        std::numeric_limits<std::uint64_t>::max() - record_start_ -
            fixed_header_target_) {
      fail(record_start_ + 20, ErrorCode::LengthOutOfRange,
           "VLR length overflows stream offset arithmetic");
      return;
    }
    const std::uint64_t record_end =
        record_start_ + fixed_header_target_ + record.data_length;
    if (record_end > header_.point_data_offset) {
      fail(record_start_ + 20, ErrorCode::LengthOutOfRange,
           "VLR length crosses Offset to Point Data boundary");
      return;
    }
    handler_.on_vlr_start(current_record_);
    state_ = State::PreVlrData;
  } else {
    handler_.on_evlr_start(current_record_);
    state_ = State::EvlrData;
  }

  (void)cursor;
}

void LasStreamParser::process_payload(Cursor& cursor, bool extended) {
  while (cursor.length > 0 && payload_remaining_ > 0 && !failed_) {
    const std::size_t block_room =
        data_block_capacity_ - data_block_length_;
    std::size_t take = std::min(cursor.length, block_room);
    take = std::min(take, static_cast<std::size_t>(payload_remaining_));

    std::memcpy(data_block_.data() + data_block_length_, cursor.ptr, take);
    cursor.ptr += take;
    cursor.length -= take;
    cursor.offset += take;
    data_block_length_ += take;
    payload_remaining_ -= take;

    if (data_block_length_ == data_block_capacity_) {
      emit_data_block(extended);
    }
  }

  if (payload_remaining_ == 0 && !failed_) {
    if (data_block_length_ > 0) {
      emit_data_block(extended);
    }
    finish_record(cursor, extended);
  }
}

void LasStreamParser::emit_data_block(bool extended) {
  const ByteView view{data_block_.data(), data_block_length_};
  const std::uint64_t data_offset = payload_start_ + payload_emitted_;
  if (extended) {
    handler_.on_evlr_data(record_start_, data_offset, view);
  } else {
    handler_.on_vlr_data(record_start_, data_offset, view);
  }
  payload_emitted_ += data_block_length_;
  data_block_length_ = 0;
}

void LasStreamParser::finish_record(Cursor& cursor, bool extended) {
  if (extended) {
    ++evlr_seen_;
    handler_.on_evlr_end(current_record_);
    if (evlr_seen_ >= header_.evlr_count) {
      state_ = State::Done;
      return;
    }
    begin_evlr(cursor);
    return;
  }

  ++vlr_seen_;
  handler_.on_vlr_end(current_record_);
  if (vlr_seen_ >= header_.vlr_count) {
    if (cursor.offset != header_.point_data_offset) {
      fail(96, ErrorCode::OffsetConflict,
           "actual VLR region end does not match Offset to Point Data");
      return;
    }
    start_point_section(cursor);
    return;
  }
  begin_pre_vlr(cursor);
}

void LasStreamParser::start_point_section(Cursor& cursor) {
  state_ = State::Points;
  point_record_.assign(header_.point_record_length, 0);
  point_record_received_ = 0;
  point_record_start_ = cursor.offset;
  point_index_ = 0;
  point_chunk_.first_index = 0;
  point_chunk_.points.clear();
  point_chunk_.raw_records.clear();

  if (header_.point_count == 0) {
    complete_point_section(cursor);
  }
}

void LasStreamParser::process_points(Cursor& cursor) {
  while (cursor.length > 0 && point_index_ < header_.point_count &&
         !failed_) {
    if (point_record_received_ == 0 && header_.evlr_count > 0 &&
        point_record_start_ >= header_.evlr_start) {
      fail(point_record_start_, ErrorCode::OffsetConflict,
           "point records cross the Start of first EVLR boundary");
      return;
    }

    const std::size_t need =
        header_.point_record_length - point_record_received_;
    const std::size_t take = std::min(cursor.length, need);
    std::memcpy(point_record_.data() + point_record_received_, cursor.ptr, take);
    cursor.ptr += take;
    cursor.length -= take;
    cursor.offset += take;
    point_record_received_ += take;

    if (point_record_received_ != header_.point_record_length) {
      return;
    }

    const std::uint64_t record_offset = point_record_start_;
    decode_point_record(point_record_.data(), point_index_, record_offset);
    ++point_index_;
    point_record_received_ = 0;
    point_record_start_ = cursor.offset;

    if (point_index_ == header_.point_count) {
      flush_point_chunk();
      complete_point_section(cursor);
      return;
    }
  }
}

void LasStreamParser::complete_point_section(Cursor& cursor) {
  if (header_.evlr_count == 0) {
    if (header_.evlr_start != 0) {
      fail(235, ErrorCode::OffsetConflict,
           "EVLR count is zero but Start of first EVLR is nonzero");
      return;
    }
    state_ = State::Done;
    return;
  }

  if (cursor.offset != header_.evlr_start) {
    fail(cursor.offset, ErrorCode::OffsetConflict,
         "point region end conflicts with Start of first EVLR");
    return;
  }
  begin_evlr(cursor);
}

void LasStreamParser::decode_point_record(const std::uint8_t* record,
                                          std::uint64_t index,
                                          std::uint64_t offset) {
  Point point{};
  point.index = index;
  point.offset = offset;
  point.point_format = header_.point_format;
  point.record_length = header_.point_record_length;
  point.canonical_record_length =
      canonical_record_length(header_.point_format);
  point.custom_extra_size =
      static_cast<std::uint16_t>(point.record_length -
                                  point.canonical_record_length);

  point.raw_x = read_i32_le(record + 0);
  point.raw_y = read_i32_le(record + 4);
  point.raw_z = read_i32_le(record + 8);
  point.x = static_cast<double>(point.raw_x) * header_.x_scale +
            header_.x_offset;
  point.y = static_cast<double>(point.raw_y) * header_.y_scale +
            header_.y_offset;
  point.z = static_cast<double>(point.raw_z) * header_.z_scale +
            header_.z_offset;
  point.intensity = read_u16_le(record + 12);

  const std::uint8_t flag_byte = record[14];
  const std::uint8_t classification_byte = record[15];

  if (header_.point_format <= 5) {
    point.return_number = static_cast<std::uint8_t>(flag_byte & 0x07U);
    point.number_of_returns =
        static_cast<std::uint8_t>((flag_byte >> 3) & 0x07U);
    point.scan_direction_flag =
        static_cast<std::uint8_t>((flag_byte >> 6) & 0x01U);
    point.edge_of_flight_line =
        static_cast<std::uint8_t>((flag_byte >> 7) & 0x01U);

    point.classification_flags_raw = classification_byte;
    point.classification =
        static_cast<std::uint8_t>(classification_byte & 0x1FU);
    point.synthetic = (classification_byte & 0x20U) != 0;
    point.key_point = (classification_byte & 0x40U) != 0;
    point.withheld = (classification_byte & 0x80U) != 0;

    const std::int8_t scan_angle_rank =
        static_cast<std::int8_t>(record[16]);
    point.scan_angle_raw = scan_angle_rank;
    point.scan_angle_degrees = static_cast<double>(scan_angle_rank);
    point.user_data = record[17];
    point.point_source_id = read_u16_le(record + 18);

    switch (header_.point_format) {
      case 1:
        point.has_gps_time = true;
        point.gps_time = read_f64_le(record + 20);
        break;
      case 2:
        point.has_rgb = true;
        point.red = read_u16_le(record + 20);
        point.green = read_u16_le(record + 22);
        point.blue = read_u16_le(record + 24);
        break;
      case 3:
        point.has_gps_time = true;
        point.gps_time = read_f64_le(record + 20);
        point.has_rgb = true;
        point.red = read_u16_le(record + 28);
        point.green = read_u16_le(record + 30);
        point.blue = read_u16_le(record + 32);
        break;
      case 4:
        point.has_gps_time = true;
        point.gps_time = read_f64_le(record + 20);
        point.has_waveform = true;
        decode_waveform(record + 28, point.waveform);
        break;
      case 5:
        point.has_gps_time = true;
        point.gps_time = read_f64_le(record + 20);
        point.has_rgb = true;
        point.red = read_u16_le(record + 28);
        point.green = read_u16_le(record + 30);
        point.blue = read_u16_le(record + 32);
        point.has_waveform = true;
        decode_waveform(record + 34, point.waveform);
        break;
      case 0:
      default:
        break;
    }
  } else {
    point.return_number = static_cast<std::uint8_t>(flag_byte & 0x0FU);
    point.number_of_returns =
        static_cast<std::uint8_t>((flag_byte >> 4) & 0x0FU);

    point.classification_flags_raw = classification_byte;
    point.synthetic = (classification_byte & 0x01U) != 0;
    point.key_point = (classification_byte & 0x02U) != 0;
    point.withheld = (classification_byte & 0x04U) != 0;
    point.overlap = (classification_byte & 0x08U) != 0;
    point.scanner_channel =
        static_cast<std::uint8_t>((classification_byte >> 4) & 0x03U);
    point.scan_direction_flag =
        static_cast<std::uint8_t>((classification_byte >> 6) & 0x01U);
    point.edge_of_flight_line =
        static_cast<std::uint8_t>((classification_byte >> 7) & 0x01U);
    point.classification = record[16];

    point.scan_angle_raw = read_i16_le(record + 17);
    point.scan_angle_degrees =
        static_cast<double>(point.scan_angle_raw) * 0.006;
    point.user_data = record[19];
    point.point_source_id = read_u16_le(record + 20);
    point.has_gps_time = true;
    point.gps_time = read_f64_le(record + 22);

    switch (header_.point_format) {
      case 7:
        point.has_rgb = true;
        point.red = read_u16_le(record + 30);
        point.green = read_u16_le(record + 32);
        point.blue = read_u16_le(record + 34);
        break;
      case 8:
        point.has_rgb = true;
        point.red = read_u16_le(record + 30);
        point.green = read_u16_le(record + 32);
        point.blue = read_u16_le(record + 34);
        point.has_near_infrared = true;
        point.near_infrared = read_u16_le(record + 36);
        break;
      case 9:
        point.has_waveform = true;
        decode_waveform(record + 30, point.waveform);
        break;
      case 10:
        point.has_rgb = true;
        point.red = read_u16_le(record + 30);
        point.green = read_u16_le(record + 32);
        point.blue = read_u16_le(record + 34);
        point.has_near_infrared = true;
        point.near_infrared = read_u16_le(record + 36);
        point.has_waveform = true;
        decode_waveform(record + 38, point.waveform);
        break;
      case 6:
      default:
        break;
    }
  }

  if (point_chunk_.points.empty()) {
    point_chunk_.first_index = index;
  }
  if (options_.include_raw_records) {
    point.raw_chunk_offset = point_chunk_.raw_records.size();
    point_chunk_.raw_records.insert(
        point_chunk_.raw_records.end(), record,
        record + header_.point_record_length);
  }
  point_chunk_.points.push_back(std::move(point));

  if (point_chunk_.points.size() >= batch_point_limit_ ||
      point_chunk_.raw_records.size() >= batch_raw_limit_) {
    flush_point_chunk();
  }
}

void LasStreamParser::flush_point_chunk() {
  if (point_chunk_.points.empty()) {
    return;
  }
  handler_.on_point_chunk(point_chunk_);
  point_chunk_.points.clear();
  point_chunk_.raw_records.clear();
}

}  // namespace las14
