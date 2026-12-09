#include "mcap_stream/mcap_stream.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace mcap_stream {

namespace {

std::uint16_t load_le16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t load_le32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t load_le64(const std::uint8_t* p) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  }
  return value;
}

template <class T>
T load_le_fixed(const std::uint8_t* p) {
  if constexpr (std::is_same_v<T, std::uint8_t>) {
    return p[0];
  } else if constexpr (std::is_same_v<T, std::uint16_t>) {
    return load_le16(p);
  } else if constexpr (std::is_same_v<T, std::uint32_t>) {
    return load_le32(p);
  } else {
    return load_le64(p);
  }
}

class Cursor {
 public:
  Cursor(std::span<const std::uint8_t> data, std::uint64_t base_offset)
      : data_(data.data()), size_(data.size()), base_offset_(base_offset) {}

  std::size_t position() const noexcept { return position_; }
  std::size_t remaining() const noexcept { return size_ - position_; }
  std::uint64_t absolute(std::size_t extra = 0) const noexcept {
    return base_offset_ + position_ + extra;
  }

  std::uint8_t read_u8() { return data_[position_++]; }

  std::span<const std::uint8_t> read_span(std::size_t count) {
    std::span<const std::uint8_t> result(data_ + position_, count);
    position_ += count;
    return result;
  }

  void advance(std::size_t count) { position_ += count; }

 private:
  const std::uint8_t* data_;
  std::size_t size_;
  std::size_t position_ = 0;
  std::uint64_t base_offset_;
};

enum class FixedResult { Complete, NeedMore, Boundary };

template <class T>
FixedResult read_fixed(Cursor& cursor, std::uint64_t& remaining,
                       std::uint8_t* buffer, std::size_t& have, T& value) {
  while (have < sizeof(T)) {
    if (remaining == 0) {
      return FixedResult::Boundary;
    }
    if (cursor.remaining() == 0) {
      return FixedResult::NeedMore;
    }
    buffer[have++] = cursor.read_u8();
    --remaining;
  }
  value = load_le_fixed<T>(buffer);
  have = 0;
  return FixedResult::Complete;
}

struct BlobState {
  bool active = false;
  bool length_decoded = false;
  std::uint8_t length_bytes[4]{};
  std::size_t length_have = 0;
  std::uint32_t declared_length = 0;
  std::uint64_t remaining = 0;
  std::uint64_t length_offset = 0;
  std::string* string_target = nullptr;
  std::vector<std::uint8_t>* bytes_target = nullptr;

  void reset() { *this = BlobState{}; }

  void arm_string(std::string& target, std::uint64_t offset) {
    reset();
    active = true;
    string_target = &target;
    length_offset = offset;
  }

  void arm_bytes(std::vector<std::uint8_t>& target, std::uint64_t offset) {
    reset();
    active = true;
    bytes_target = &target;
    length_offset = offset;
  }
};

enum class BlobResult { Complete, NeedMore, Failed };

bool is_valid_utf8(std::string_view text) {
  std::size_t i = 0;
  while (i < text.size()) {
    const auto byte = static_cast<unsigned char>(text[i]);
    if (byte < 0x80) {
      ++i;
      continue;
    }

    std::size_t expected_length = 0;
    std::uint32_t codepoint = 0;
    if ((byte & 0xE0) == 0xC0) {
      expected_length = 2;
      codepoint = byte & 0x1F;
    } else if ((byte & 0xF0) == 0xE0) {
      expected_length = 3;
      codepoint = byte & 0x0F;
    } else if ((byte & 0xF8) == 0xF0) {
      expected_length = 4;
      codepoint = byte & 0x07;
    } else {
      return false;
    }

    if (i + expected_length > text.size()) {
      return false;
    }
    for (std::size_t j = 1; j < expected_length; ++j) {
      const auto continuation = static_cast<unsigned char>(text[i + j]);
      if ((continuation & 0xC0) != 0x80) {
        return false;
      }
      codepoint = (codepoint << 6) | (continuation & 0x3F);
    }

    if (codepoint < 0x80 || codepoint > 0x10FFFF ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
      return false;
    }
    i += expected_length;
  }
  return true;
}

struct CrcByteTable {
  std::array<std::uint32_t, 256> table{};

  CrcByteTable() {
  for (std::uint32_t i = 0; i < 256; ++i) {
    std::uint32_t crc = i;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 1U) ? (0xEDB88320U ^ (crc >> 1)) : (crc >> 1);
    }
    table[i] = crc;
  }
}
};

void crc32_update(std::uint32_t& crc, std::span<const std::uint8_t> data) {
  static const CrcByteTable tables;
  std::size_t offset = 0;
  for (; offset + 4 <= data.size(); offset += 4) {
    crc = tables.table[(crc ^ data[offset]) & 0xFFU] ^ (crc >> 8);
    crc = tables.table[(crc ^ data[offset + 1]) & 0xFFU] ^ (crc >> 8);
    crc = tables.table[(crc ^ data[offset + 2]) & 0xFFU] ^ (crc >> 8);
    crc = tables.table[(crc ^ data[offset + 3]) & 0xFFU] ^ (crc >> 8);
  }
  for (; offset < data.size(); ++offset) {
    crc = tables.table[(crc ^ data[offset]) & 0xFFU] ^ (crc >> 8);
  }
}

std::uint32_t crc32_finish(std::uint32_t crc) { return crc ^ 0xFFFFFFFFU; }

bool is_known_opcode(std::uint8_t opcode) {
  return opcode >= static_cast<std::uint8_t>(Opcode::Header) &&
         opcode <= static_cast<std::uint8_t>(Opcode::DataEnd);
}

ErrorDetail make_error(ErrorKind kind, std::uint64_t offset,
                       std::uint8_t opcode, std::string message,
                       std::uint64_t field_offset = 0) {
  ErrorDetail error;
  error.kind = kind;
  error.offset = offset;
  error.length_offset = field_offset;
  error.opcode = opcode;
  error.message = std::move(message);
  error.record_type = opcode_name(opcode);
  return error;
}

BlobResult process_blob(Cursor& cursor, std::uint64_t& record_remaining,
                        BlobState& blob, const Options& options,
                        ErrorDetail& error) {
  if (!blob.active) {
    error = make_error(ErrorKind::InvalidRecordLayout, 0, 0,
                       "blob field was not armed");
    return BlobResult::Failed;
  }

  if (!blob.length_decoded) {
    while (blob.length_have < 4) {
      if (record_remaining == 0) {
        error = make_error(ErrorKind::RecordBodyTooShort,
                           blob.length_offset, 0,
                           "truncated length-prefixed field",
                           blob.length_offset);
        return BlobResult::Failed;
      }
      if (cursor.remaining() == 0) {
        return BlobResult::NeedMore;
      }
      blob.length_bytes[blob.length_have++] = cursor.read_u8();
      --record_remaining;
    }

    blob.declared_length = load_le32(blob.length_bytes);
    blob.length_decoded = true;
    blob.remaining = blob.declared_length;

    if (blob.declared_length > record_remaining) {
      error = make_error(ErrorKind::RecordLengthOverflow,
                         blob.length_offset, 0,
                         "length-prefixed field exceeds enclosing record",
                         blob.length_offset);
      error.expected = record_remaining;
      error.actual = blob.declared_length;
      return BlobResult::Failed;
    }
    if (options.max_field_bytes != 0 &&
        blob.declared_length > options.max_field_bytes) {
      error = make_error(ErrorKind::RecordLengthOverflow,
                          blob.length_offset, 0,
                          "length-prefixed field exceeds configured limit",
                          blob.length_offset);
      error.expected = options.max_field_bytes;
      error.actual = blob.declared_length;
      return BlobResult::Failed;
    }
  }

  while (blob.remaining > 0) {
    if (record_remaining == 0) {
      error = make_error(ErrorKind::RecordBodyTooShort,
                         blob.length_offset, 0,
                         "truncated length-prefixed field payload");
      return BlobResult::Failed;
    }
    const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(
        {cursor.remaining(), blob.remaining, record_remaining}));
    if (take == 0) {
      return BlobResult::NeedMore;
    }
    const auto part = cursor.read_span(take);
    if (blob.string_target != nullptr) {
      blob.string_target->append(reinterpret_cast<const char*>(part.data()),
                                part.size());
    } else if (blob.bytes_target != nullptr) {
      blob.bytes_target->insert(blob.bytes_target->end(), part.begin(),
                                part.end());
    }
    blob.remaining -= take;
    record_remaining -= take;
  }

  if (blob.string_target != nullptr && options.validate_utf8 &&
      !is_valid_utf8(*blob.string_target)) {
    error = make_error(ErrorKind::InvalidUtf8, blob.length_offset, 0,
                       "MCAP string is not valid UTF-8",
                       blob.length_offset);
    return BlobResult::Failed;
  }

  blob.active = false;
  return BlobResult::Complete;
}

enum class TopState {
  LeadingMagic,
  RecordPrefix,
  RecordBody,
  TrailingMagic,
  Complete,
};

enum class InnerTop { Prefix, Body };

enum class BodyPhase {
  Start,
  SkipBody,
  HeaderProfile,
  HeaderLibrary,
  SchemaId,
  SchemaName,
  SchemaEncoding,
  SchemaData,
  ChannelId,
  ChannelSchemaId,
  ChannelTopic,
  ChannelMessageEncoding,
  ChannelMetadataCount,
  ChannelMetadataKey,
  ChannelMetadataValue,
  MessageChannelId,
  MessageSequence,
  MessageLogTime,
  MessagePublishTime,
  MessageData,
  AttachmentLogTime,
  AttachmentCreateTime,
  AttachmentName,
  AttachmentMediaType,
  AttachmentData,
  DataEndCrc,
  FooterSummaryStart,
  FooterSummaryOffsetStart,
  FooterCrc,
  StatisticsMessageCount,
  StatisticsSchemaCount,
  StatisticsChannelCount,
  StatisticsAttachmentCount,
  StatisticsMetadataCount,
  StatisticsChunkCount,
  StatisticsStartTime,
  StatisticsEndTime,
  StatisticsMapCount,
  StatisticsMapKey,
  StatisticsMapValue,
  SummaryOffsetGroupOpcode,
  SummaryOffsetStart,
  SummaryOffsetLength,
  ChunkStartTime,
  ChunkEndTime,
  ChunkUncompressedSize,
  ChunkCrc,
  ChunkCompression,
  ChunkCompressedSize,
  ChunkPayload,
};

struct SchemaState {
  std::uint16_t id = 0;
  std::string name;
};

struct ChannelState {
  std::uint16_t id = 0;
  std::uint16_t schema_id = 0;
  std::string topic;
  std::string message_encoding;
};

}  // namespace

class Parser::Impl {
 public:
  Impl(EventHandler& handler, Options options)
      : handler_(handler), options_(std::move(options)) {}

  Status feed(std::span<const std::uint8_t> bytes) {
    if (failed_) {
      return Status(last_error_);
    }
    Cursor cursor(bytes, seen_);
    const Status status = process(cursor);
    seen_ += cursor.position();
    if (!status.ok()) {
      failed_ = true;
      last_error_ = status.error();
    }
    return status;
  }

  Status finish() {
    if (failed_) {
      return Status(last_error_);
    }
    if (top_ == TopState::Complete) {
      return Status::success();
    }
    ErrorDetail error = make_error(
        ErrorKind::TruncatedStream, seen_, opcode_,
        "stream ended before complete MCAP footer and trailing magic");
    return reject(std::move(error));
  }

  bool failed() const noexcept { return failed_; }
  const ErrorDetail& last_error() const noexcept { return last_error_; }
  std::uint64_t bytes_seen() const noexcept { return seen_; }

  std::size_t committed_channel_count() const noexcept {
    return channels_.size();
  }

  std::optional<RegisteredChannel> committed_channel(
      std::uint16_t id) const {
    const auto it = channels_.find(id);
    if (it == channels_.end()) {
      return std::nullopt;
    }
    return RegisteredChannel{it->second.id, it->second.schema_id,
                             it->second.topic, it->second.message_encoding};
  }

  EventHandler& handler_;
  Options options_;

 private:
  Status reject(ErrorDetail error) {
    failed_ = true;
    last_error_ = error;
    return Status(std::move(error));
  }

  ErrorDetail current_error(ErrorKind kind, std::string message,
                            std::uint64_t field_offset = 0) const {
    return make_error(kind, record_start_, opcode_, std::move(message),
                      field_offset);
  }

  void reset_header_event() {
    header_.profile.clear();
    header_.library.clear();
    header_.offset = 0;
  }

  void reset_schema_event() {
    schema_.id = 0;
    schema_.name.clear();
    schema_.encoding.clear();
    schema_.data.clear();
    schema_.offset = 0;
  }

  void reset_channel_event() {
    channel_.id = 0;
    channel_.schema_id = 0;
    channel_.topic.clear();
    channel_.message_encoding.clear();
    channel_.metadata.clear();
    channel_.offset = 0;
  }

  void reset_message_event() {
    message_.channel_id = 0;
    message_.sequence = 0;
    message_.log_time = 0;
    message_.publish_time = 0;
    message_.data.clear();
    message_.offset = 0;
    message_.chunk_offset = 0;
    message_.inside_chunk = false;
  }

  void reset_attachment_event() {
    attachment_.log_time = 0;
    attachment_.create_time = 0;
    attachment_.name.clear();
    attachment_.media_type.clear();
    attachment_.data.clear();
    attachment_.offset = 0;
  }

  void reset_statistics_event() {
    statistics_ = StatisticsEvent{};
  }

  void reset_summary_offset_event() {
    summary_offset_ = SummaryOffsetEvent{};
  }

  Status process(Cursor& cursor) {
    while (cursor.remaining() > 0) {
      switch (top_) {
        case TopState::LeadingMagic: {
          const Status status = process_magic(cursor, false);
          if (!status.ok()) {
            return status;
          }
          break;
        }
        case TopState::TrailingMagic: {
          const Status status = process_magic(cursor, true);
          if (!status.ok()) {
            return status;
          }
          break;
        }
        case TopState::RecordPrefix: {
          const Status status = process_prefix(cursor);
          if (!status.ok()) {
            return status;
          }
          break;
        }
        case TopState::RecordBody: {
          const Status status = process_body(cursor);
          if (!status.ok()) {
            return status;
          }
          break;
        }
        case TopState::Complete:
          return reject(make_error(
              ErrorKind::UnexpectedTrailingBytes, cursor.absolute(), 0,
              "bytes exist after final MCAP magic"));
      }
    }
    return Status::success();
  }

  Status process_magic(Cursor& cursor, bool trailing) {
    while (magic_have_ < kMagicSize && cursor.remaining() > 0) {
      if (magic_have_ == 0) {
        magic_start_ = cursor.absolute();
      }
      const std::uint64_t offset = cursor.absolute();
      const std::uint8_t byte = cursor.read_u8();
      if (byte != kMagic[magic_have_]) {
        const ErrorKind kind = trailing
                                   ? ErrorKind::TrailingMagicMismatch
                                   : ErrorKind::MagicMismatch;
        ErrorDetail error = make_error(
            kind, offset, 0,
            trailing ? "trailing MCAP magic mismatch"
                     : "leading MCAP magic mismatch at magic byte",
            offset);
        error.record_type = trailing ? "TrailingMagic" : "Magic";
        return reject(std::move(error));
      }
      ++magic_have_;
    }

    if (magic_have_ == kMagicSize) {
      handler_.on_magic(MagicEvent{magic_start_, trailing});
      if (trailing) {
        top_ = TopState::Complete;
      } else {
        top_ = TopState::RecordPrefix;
        prefix_have_ = 0;
      }
    }
    return Status::success();
  }

  Status process_prefix(Cursor& cursor) {
    while (prefix_have_ < kRecordPrefixSize && cursor.remaining() > 0) {
      if (prefix_have_ == 0) {
        record_start_ = cursor.absolute();
      }
      prefix_buffer_[prefix_have_++] = cursor.read_u8();
    }
    if (prefix_have_ < kRecordPrefixSize) {
      return Status::success();
    }

    opcode_ = prefix_buffer_[0];
    record_length_ = load_le64(prefix_buffer_ + 1);
    length_offset_ = record_start_ + 1;
    body_start_ = record_start_ + kRecordPrefixSize;

    if (record_length_ > std::numeric_limits<std::uint64_t>::max() -
                             body_start_) {
      return reject(current_error(
          ErrorKind::RecordLengthOverflow,
          "record length overflows 64-bit file offset", length_offset_));
    }

    if (!header_seen_ && opcode_ != static_cast<std::uint8_t>(Opcode::Header)) {
      return reject(current_error(ErrorKind::UnexpectedFirstRecord,
                                  "first record after magic must be Header",
                                  length_offset_));
    }
    header_seen_ = true;
    body_remaining_ = record_length_;
    top_ = TopState::RecordBody;
    return start_body();
  }

  Status start_body() {
    fixed_have_ = 0;
    blob_.reset();
    metadata_count_ = 0;
    metadata_seen_ = 0;
    map_count_ = 0;
    map_seen_ = 0;
    metadata_key_.clear();
    metadata_value_.clear();

    const bool legacy_data_end =
        options_.accept_legacy_data_end &&
        opcode_ == kDataEndLegacyOpcode && record_length_ == 4;

    if (opcode_ == static_cast<std::uint8_t>(Opcode::Header)) {
      reset_header_event();
      header_.offset = record_start_;
      phase_ = BodyPhase::HeaderProfile;
    } else if (opcode_ == static_cast<std::uint8_t>(Opcode::Schema)) {
      reset_schema_event();
      schema_.offset = record_start_;
      phase_ = BodyPhase::SchemaId;
    } else if (opcode_ == static_cast<std::uint8_t>(Opcode::Channel)) {
      reset_channel_event();
      channel_.offset = record_start_;
      phase_ = BodyPhase::ChannelId;
    } else if (opcode_ == static_cast<std::uint8_t>(Opcode::Message)) {
      reset_message_event();
      message_.offset = record_start_;
      phase_ = BodyPhase::MessageChannelId;
    } else if (opcode_ == static_cast<std::uint8_t>(Opcode::Attachment)) {
      reset_attachment_event();
      attachment_.offset = record_start_;
      phase_ = BodyPhase::AttachmentLogTime;
    } else if (opcode_ == static_cast<std::uint8_t>(Opcode::DataEnd) ||
               legacy_data_end) {
      data_end_ = DataEndEvent{};
      data_end_.offset = record_start_;
      phase_ = BodyPhase::DataEndCrc;
    } else if (opcode_ == static_cast<std::uint8_t>(Opcode::Footer)) {
      footer_ = FooterEvent{};
      footer_.offset = record_start_;
      phase_ = BodyPhase::FooterSummaryStart;
    } else if (opcode_ == static_cast<std::uint8_t>(Opcode::Statistics)) {
      reset_statistics_event();
      statistics_.offset = record_start_;
      phase_ = BodyPhase::StatisticsMessageCount;
    } else if (opcode_ == static_cast<std::uint8_t>(Opcode::SummaryOffset)) {
      reset_summary_offset_event();
      summary_offset_.offset = record_start_;
      phase_ = BodyPhase::SummaryOffsetGroupOpcode;
    } else if (opcode_ == static_cast<std::uint8_t>(Opcode::Chunk)) {
      chunk_ = ChunkEvent{};
      chunk_.offset = record_start_;
      chunk_crc_ = 0xFFFFFFFFU;
      chunk_payload_seen_ = 0;
      chunk_crc_offset_ = 0;
      reset_inner_state();
      phase_ = BodyPhase::ChunkStartTime;
    } else {
      phase_ = BodyPhase::SkipBody;
    }
    return Status::success();
  }

  Status process_body(Cursor& cursor) {
    while (cursor.remaining() > 0) {
      const Status status = step_body(cursor);
      if (!status.ok()) {
        return status;
      }
      if (top_ != TopState::RecordBody) {
        return Status::success();
      }
    }
    return Status::success();
  }

  Status advance_blob(Cursor& cursor) {
    ErrorDetail error;
    const BlobResult result =
        process_blob(cursor, body_remaining_, blob_, options_, error);
    if (result == BlobResult::NeedMore) {
      return Status::success();
    }
    if (result == BlobResult::Failed) {
      if (error.opcode == 0) {
        error.opcode = opcode_;
        error.record_type = opcode_name(opcode_);
      }
      return reject(std::move(error));
    }
    return Status::success();
  }

  template <class T>
  Status read_outer_fixed(Cursor& cursor, T& value,
                           ErrorKind kind = ErrorKind::RecordBodyTooShort) {
    const FixedResult result = read_fixed(cursor, body_remaining_,
                                         fixed_buffer_, fixed_have_, value);
    if (result == FixedResult::NeedMore) {
      return Status::success();
    }
    if (result == FixedResult::Boundary) {
      return reject(current_error(kind, "record body is shorter than fixed field",
                                 length_offset_));
    }
    return Status::success();
  }

  Status finish_record() {
    top_ = TopState::RecordPrefix;
    prefix_have_ = 0;
    phase_ = BodyPhase::Start;
    fixed_have_ = 0;
    blob_.reset();
    return Status::success();
  }

  Status check_exact_body() {
    if (body_remaining_ != 0) {
      return reject(current_error(ErrorKind::InvalidRecordLayout,
                                  "record has trailing bytes after final field",
                                  length_offset_));
    }
    return Status::success();
  }

  const ChannelState* find_channel(std::uint16_t id) const {
    auto pending = pending_channels_.find(id);
    if (pending != pending_channels_.end()) {
      return &pending->second;
    }
    auto committed = channels_.find(id);
    if (committed != channels_.end()) {
      return &committed->second;
    }
    return nullptr;
  }

  Status finish_header() {
    Status exact = check_exact_body();
    if (!exact.ok()) {
      return exact;
    }
    handler_.on_header(header_);
    return finish_record();
  }

  Status finish_schema() {
    Status exact = check_exact_body();
    if (!exact.ok()) {
      return exact;
    }
    schemas_.insert_or_assign(schema_.id,
                              SchemaState{schema_.id, schema_.name});
    handler_.on_schema(schema_);
    return finish_record();
  }

  Status finish_channel() {
    Status exact = check_exact_body();
    if (!exact.ok()) {
      return exact;
    }
    channels_.insert_or_assign(
        channel_.id,
        ChannelState{channel_.id, channel_.schema_id, channel_.topic,
                     channel_.message_encoding});
    handler_.on_channel(channel_);
    return finish_record();
  }

  Status finish_message() {
    Status exact = check_exact_body();
    if (!exact.ok()) {
      return exact;
    }
    message_.chunk_offset = 0;
    message_.inside_chunk = false;
    if (find_channel(message_.channel_id) == nullptr) {
      ErrorDetail error = current_error(
          ErrorKind::UnregisteredChannel,
          "Message references unregistered channel_id", body_start_);
      error.actual = message_.channel_id;
      return reject(std::move(error));
    }
    handler_.on_message(message_);
    message_.data.clear();
    return finish_record();
  }

  Status finish_attachment() {
    Status exact = check_exact_body();
    if (!exact.ok()) {
      return exact;
    }
    handler_.on_attachment(attachment_);
    attachment_.data.clear();
    return finish_record();
  }

  Status finish_data_end() {
    Status exact = check_exact_body();
    if (!exact.ok()) {
      return exact;
    }
    handler_.on_data_end(data_end_);
    return finish_record();
  }

  Status finish_footer() {
    Status exact = check_exact_body();
    if (!exact.ok()) {
      return exact;
    }
    handler_.on_footer(footer_);
    top_ = TopState::TrailingMagic;
    magic_have_ = 0;
    fixed_have_ = 0;
    blob_.reset();
    return Status::success();
  }

  Status finish_statistics() {
    Status exact = check_exact_body();
    if (!exact.ok()) {
      return exact;
    }
    handler_.on_statistics(statistics_);
    SummaryEvent summary;
    summary.offset = statistics_.offset;
    summary.statistics = statistics_;
    handler_.on_summary(summary);
    return finish_record();
  }

  Status finish_summary_offset() {
    Status exact = check_exact_body();
    if (!exact.ok()) {
      return exact;
    }
    handler_.on_summary_offset(summary_offset_);
    SummaryEvent summary;
    summary.offset = summary_offset_.offset;
    summary.summary_offset = summary_offset_;
    handler_.on_summary(summary);
    return finish_record();
  }

  Status step_body(Cursor& cursor) {
    switch (phase_) {
      case BodyPhase::SkipBody: {
        const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(
            {cursor.remaining(), body_remaining_,
             static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())}));
        cursor.advance(take);
        body_remaining_ -= take;
        if (body_remaining_ == 0) {
          if (!is_known_opcode(opcode_)) {
            handler_.on_unknown_record(
                UnknownRecordEvent{opcode_, record_start_, record_length_});
          }
          return finish_record();
        }
        return Status::success();
      }

      case BodyPhase::HeaderProfile:
        if (!blob_.active) {
          blob_.arm_string(header_.profile, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        phase_ = BodyPhase::HeaderLibrary;
        return Status::success();

      case BodyPhase::HeaderLibrary:
        if (!blob_.active) {
          blob_.arm_string(header_.library, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        return finish_header();

      case BodyPhase::SchemaId: {
        std::uint16_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        schema_.id = value;
        phase_ = BodyPhase::SchemaName;
        return Status::success();
      }
      case BodyPhase::SchemaName:
        if (!blob_.active) {
          blob_.arm_string(schema_.name, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        phase_ = BodyPhase::SchemaEncoding;
        return Status::success();
      case BodyPhase::SchemaEncoding:
        if (!blob_.active) {
          blob_.arm_string(schema_.encoding, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        phase_ = BodyPhase::SchemaData;
        return Status::success();
      case BodyPhase::SchemaData:
        if (!blob_.active) {
          blob_.arm_bytes(schema_.data, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        return finish_schema();

      case BodyPhase::ChannelId: {
        std::uint16_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        channel_.id = value;
        phase_ = BodyPhase::ChannelSchemaId;
        return Status::success();
      }
      case BodyPhase::ChannelSchemaId: {
        std::uint16_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        channel_.schema_id = value;
        phase_ = BodyPhase::ChannelTopic;
        return Status::success();
      }
      case BodyPhase::ChannelTopic:
        if (!blob_.active) {
          blob_.arm_string(channel_.topic, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        phase_ = BodyPhase::ChannelMessageEncoding;
        return Status::success();
      case BodyPhase::ChannelMessageEncoding:
        if (!blob_.active) {
          blob_.arm_string(channel_.message_encoding, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        phase_ = BodyPhase::ChannelMetadataCount;
        return Status::success();
      case BodyPhase::ChannelMetadataCount: {
        std::uint32_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        metadata_count_ = value;
        metadata_seen_ = 0;
        phase_ = metadata_count_ == 0 ? BodyPhase::Start
                                     : BodyPhase::ChannelMetadataKey;
        if (metadata_count_ == 0) {
          return finish_channel();
        }
        return Status::success();
      }
      case BodyPhase::ChannelMetadataKey:
        if (!blob_.active) {
          metadata_key_.clear();
          blob_.arm_string(metadata_key_, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        phase_ = BodyPhase::ChannelMetadataValue;
        return Status::success();
      case BodyPhase::ChannelMetadataValue:
        if (!blob_.active) {
          metadata_value_.clear();
          blob_.arm_string(metadata_value_, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        channel_.metadata.push_back(
            ChannelMetadataEntry{std::move(metadata_key_),
                                std::move(metadata_value_)});
        ++metadata_seen_;
        if (metadata_seen_ == metadata_count_) {
          return finish_channel();
        }
        phase_ = BodyPhase::ChannelMetadataKey;
        return Status::success();

      case BodyPhase::MessageChannelId: {
        std::uint16_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        message_.channel_id = value;
        phase_ = BodyPhase::MessageSequence;
        return Status::success();
      }
      case BodyPhase::MessageSequence: {
        std::uint32_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        message_.sequence = value;
        phase_ = BodyPhase::MessageLogTime;
        return Status::success();
      }
      case BodyPhase::MessageLogTime: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        message_.log_time = value;
        phase_ = BodyPhase::MessagePublishTime;
        return Status::success();
      }
      case BodyPhase::MessagePublishTime: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        message_.publish_time = value;
        phase_ = BodyPhase::MessageData;
        return Status::success();
      }
      case BodyPhase::MessageData:
        if (!blob_.active) {
          blob_.arm_bytes(message_.data, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        return finish_message();

      case BodyPhase::AttachmentLogTime: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        attachment_.log_time = value;
        phase_ = BodyPhase::AttachmentCreateTime;
        return Status::success();
      }
      case BodyPhase::AttachmentCreateTime: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        attachment_.create_time = value;
        phase_ = BodyPhase::AttachmentName;
        return Status::success();
      }
      case BodyPhase::AttachmentName:
        if (!blob_.active) {
          blob_.arm_string(attachment_.name, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        phase_ = BodyPhase::AttachmentMediaType;
        return Status::success();
      case BodyPhase::AttachmentMediaType:
        if (!blob_.active) {
          blob_.arm_string(attachment_.media_type, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        phase_ = BodyPhase::AttachmentData;
        return Status::success();
      case BodyPhase::AttachmentData:
        if (!blob_.active) {
          blob_.arm_bytes(attachment_.data, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        return finish_attachment();

      case BodyPhase::DataEndCrc: {
        std::uint32_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        data_end_.data_section_crc = value;
        return finish_data_end();
      }

      case BodyPhase::FooterSummaryStart: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        footer_.summary_start = value;
        phase_ = BodyPhase::FooterSummaryOffsetStart;
        return Status::success();
      }
      case BodyPhase::FooterSummaryOffsetStart: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        footer_.summary_offset_start = value;
        phase_ = BodyPhase::FooterCrc;
        return Status::success();
      }
      case BodyPhase::FooterCrc: {
        std::uint32_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) {
          return status;
        }
        footer_.summary_crc = value;
        return finish_footer();
      }

      case BodyPhase::StatisticsMessageCount: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        statistics_.message_count = value;
        phase_ = BodyPhase::StatisticsSchemaCount;
        return Status::success();
      }
      case BodyPhase::StatisticsSchemaCount: {
        std::uint16_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        statistics_.schema_count = value;
        phase_ = BodyPhase::StatisticsChannelCount;
        return Status::success();
      }
      case BodyPhase::StatisticsChannelCount: {
        std::uint32_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        statistics_.channel_count = value;
        phase_ = BodyPhase::StatisticsAttachmentCount;
        return Status::success();
      }
      case BodyPhase::StatisticsAttachmentCount: {
        std::uint32_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        statistics_.attachment_count = value;
        phase_ = BodyPhase::StatisticsMetadataCount;
        return Status::success();
      }
      case BodyPhase::StatisticsMetadataCount: {
        std::uint32_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        statistics_.metadata_count = value;
        phase_ = BodyPhase::StatisticsChunkCount;
        return Status::success();
      }
      case BodyPhase::StatisticsChunkCount: {
        std::uint32_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        statistics_.chunk_count = value;
        phase_ = BodyPhase::StatisticsStartTime;
        return Status::success();
      }
      case BodyPhase::StatisticsStartTime: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        statistics_.message_start_time = value;
        phase_ = BodyPhase::StatisticsEndTime;
        return Status::success();
      }
      case BodyPhase::StatisticsEndTime: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        statistics_.message_end_time = value;
        phase_ = BodyPhase::StatisticsMapCount;
        return Status::success();
      }
      case BodyPhase::StatisticsMapCount: {
        std::uint32_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        map_count_ = value;
        map_seen_ = 0;
        phase_ = map_count_ == 0 ? BodyPhase::Start
                                 : BodyPhase::StatisticsMapKey;
        if (map_count_ == 0) {
          return finish_statistics();
        }
        return Status::success();
      }
      case BodyPhase::StatisticsMapKey: {
        std::uint16_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        map_key_u16_ = value;
        phase_ = BodyPhase::StatisticsMapValue;
        return Status::success();
      }
      case BodyPhase::StatisticsMapValue: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        statistics_.channel_message_counts.push_back({map_key_u16_, value});
        ++map_seen_;
        if (map_seen_ == map_count_) {
          return finish_statistics();
        }
        phase_ = BodyPhase::StatisticsMapKey;
        return Status::success();
      }

      case BodyPhase::SummaryOffsetGroupOpcode: {
        std::uint8_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        summary_offset_.group_opcode = value;
        phase_ = BodyPhase::SummaryOffsetStart;
        return Status::success();
      }
      case BodyPhase::SummaryOffsetStart: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        summary_offset_.group_start = value;
        phase_ = BodyPhase::SummaryOffsetLength;
        return Status::success();
      }
      case BodyPhase::SummaryOffsetLength: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        summary_offset_.group_length = value;
        return finish_summary_offset();
      }

      case BodyPhase::ChunkStartTime: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        chunk_.message_start_time = value;
        phase_ = BodyPhase::ChunkEndTime;
        return Status::success();
      }
      case BodyPhase::ChunkEndTime: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        chunk_.message_end_time = value;
        phase_ = BodyPhase::ChunkUncompressedSize;
        return Status::success();
      }
      case BodyPhase::ChunkUncompressedSize: {
        std::uint64_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        chunk_.uncompressed_size = value;
        phase_ = BodyPhase::ChunkCrc;
        return Status::success();
      }
      case BodyPhase::ChunkCrc: {
        chunk_crc_offset_ = cursor.absolute();
        std::uint32_t value = 0;
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        chunk_.expected_crc = value;
        phase_ = BodyPhase::ChunkCompression;
        return Status::success();
      }
      case BodyPhase::ChunkCompression:
        if (!blob_.active) {
          blob_.arm_string(chunk_.compression, cursor.absolute());
        }
        if (Status status = advance_blob(cursor); !status.ok()) {
          return status;
        }
        if (blob_.active) {
          return Status::success();
        }
        phase_ = BodyPhase::ChunkCompressedSize;
        return Status::success();
      case BodyPhase::ChunkCompressedSize: {
        std::uint64_t value = 0;
        chunk_compressed_size_offset_ = cursor.absolute();
        Status status = read_outer_fixed(cursor, value);
        if (!status.ok() || fixed_have_ != 0) return status;
        chunk_.compressed_size = value;
        chunk_.payload_offset = cursor.absolute();
        chunk_.payload_size = value;

        if (chunk_.compressed_size != body_remaining_) {
          ErrorDetail error = current_error(
              ErrorKind::ChunkBounds,
              "Chunk compressed_size does not match remaining record body",
              chunk_compressed_size_offset_);
          error.expected = body_remaining_;
          error.actual = chunk_.compressed_size;
          return reject(std::move(error));
        }
        if (chunk_.payload_offset >
            std::numeric_limits<std::uint64_t>::max() - chunk_.compressed_size) {
          return reject(current_error(ErrorKind::ChunkBounds,
                                      "Chunk payload offset overflows",
                                      chunk_compressed_size_offset_));
        }
        const bool raw = chunk_.compression.empty() ||
                         chunk_.compression == "none" ||
                         chunk_.compression == "raw";
        if (!raw) {
          ErrorDetail error = current_error(
              ErrorKind::UnsupportedCompression,
              "this zero-dependency decoder supports only uncompressed Chunks",
              chunk_compressed_size_offset_);
          error.message += ": compression=";
          error.message += chunk_.compression;
          return reject(std::move(error));
        }
        if (chunk_.uncompressed_size != chunk_.compressed_size) {
          ErrorDetail error = current_error(
              ErrorKind::ChunkBounds,
              "uncompressed_size does not match raw Chunk payload size",
              chunk_compressed_size_offset_);
          error.expected = chunk_.compressed_size;
          error.actual = chunk_.uncompressed_size;
          return reject(std::move(error));
        }
        handler_.on_chunk_begin(chunk_);
        phase_ = BodyPhase::ChunkPayload;
        return Status::success();
      }
      case BodyPhase::ChunkPayload:
        return process_chunk_payload(cursor);
      case BodyPhase::Start:
        return reject(current_error(ErrorKind::InvalidRecordLayout,
                                    "body phase was not initialized"));
    }
    return Status::success();
  }

  Status process_chunk_payload(Cursor& cursor) {
    if (body_remaining_ == 0) {
      return finish_chunk();
    }
    const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(
        {cursor.remaining(), body_remaining_,
         static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())}));
    const std::uint64_t payload_offset = cursor.absolute();
    const auto payload = cursor.read_span(take);
    body_remaining_ -= take;
    chunk_payload_seen_ += take;
    crc32_update(chunk_crc_, payload);

    Status status = process_inner_payload(payload, payload_offset);
    if (!status.ok()) {
      return status;
    }
    if (body_remaining_ == 0) {
      return finish_chunk();
    }
    return Status::success();
  }

  void reset_inner_state() {
    inner_top_ = InnerTop::Prefix;
    inner_prefix_have_ = 0;
    inner_fixed_have_ = 0;
    inner_blob_.reset();
    inner_metadata_count_ = 0;
    inner_metadata_seen_ = 0;
    inner_metadata_key_.clear();
    inner_metadata_value_.clear();
    inner_record_start_ = 0;
    inner_length_offset_ = 0;
    inner_body_start_ = 0;
    inner_body_remaining_ = 0;
    inner_opcode_ = 0;
    inner_phase_ = BodyPhase::Start;
    inner_map_count_ = 0;
    inner_map_seen_ = 0;
    inner_map_key_u16_ = 0;
  }

  void init_inner_body() {
    inner_fixed_have_ = 0;
    inner_blob_.reset();
    inner_metadata_count_ = 0;
    inner_metadata_seen_ = 0;
    inner_metadata_key_.clear();
    inner_metadata_value_.clear();

    switch (static_cast<Opcode>(inner_opcode_)) {
      case Opcode::Schema:
        reset_schema_event();
        schema_.offset = inner_record_start_;
        inner_phase_ = BodyPhase::SchemaId;
        break;
      case Opcode::Channel:
        reset_channel_event();
        channel_.offset = inner_record_start_;
        inner_phase_ = BodyPhase::ChannelId;
        break;
      case Opcode::Message:
        reset_message_event();
        message_.offset = inner_record_start_;
        inner_phase_ = BodyPhase::MessageChannelId;
        break;
      default:
        inner_phase_ = BodyPhase::SkipBody;
        break;
    }
  }

  Status process_inner_payload(std::span<const std::uint8_t> payload,
                               std::uint64_t base_offset) {
    Cursor cursor(payload, base_offset);
    while (cursor.remaining() > 0) {
      if (inner_top_ == InnerTop::Prefix) {
        while (inner_prefix_have_ < kRecordPrefixSize &&
               cursor.remaining() > 0) {
          if (inner_prefix_have_ == 0) {
            inner_record_start_ = cursor.absolute();
          }
          inner_prefix_[inner_prefix_have_++] = cursor.read_u8();
        }
        if (inner_prefix_have_ < kRecordPrefixSize) {
          return Status::success();
        }

        inner_opcode_ = inner_prefix_[0];
        const std::uint64_t inner_length = load_le64(inner_prefix_ + 1);
        inner_record_length_ = inner_length;
        inner_length_offset_ = inner_record_start_ + 1;
        inner_body_start_ = inner_record_start_ + kRecordPrefixSize;
        const std::uint64_t parent_end =
            chunk_.payload_offset + chunk_.payload_size;

        if (inner_body_start_ > parent_end ||
            inner_length > parent_end - inner_body_start_) {
          ErrorDetail error = make_error(
              ErrorKind::InnerRecordOverflow, inner_record_start_,
              static_cast<std::uint8_t>(Opcode::Chunk),
              "inner record length exceeds enclosing Chunk payload boundary",
              inner_length_offset_);
          error.inner_opcode = inner_opcode_;
          error.expected = parent_end - inner_body_start_;
          error.actual = inner_length;
          return reject(std::move(error));
        }

        inner_body_remaining_ = inner_length;
        inner_top_ = InnerTop::Body;
        init_inner_body();
      }

      if (cursor.remaining() == 0) {
        return Status::success();
      }
      const Status status = step_inner_body(cursor);
      if (!status.ok()) {
        return status;
      }
      if (inner_top_ == InnerTop::Prefix) {
        continue;
      }
      if (cursor.remaining() == 0) {
        return Status::success();
      }
    }
    return Status::success();
  }

  Status advance_inner_blob(Cursor& cursor) {
    ErrorDetail error;
    const BlobResult result = process_blob(
        cursor, inner_body_remaining_, inner_blob_, options_, error);
    if (result == BlobResult::NeedMore) {
      return Status::success();
    }
    if (result == BlobResult::Failed) {
      if (error.opcode == 0) {
        error.opcode = static_cast<std::uint8_t>(Opcode::Chunk);
        error.inner_opcode = inner_opcode_;
        error.record_type =
            std::string("Chunk/") + opcode_name(inner_opcode_);
      }
      return reject(std::move(error));
    }
    return Status::success();
  }

  template <class T>
  Status read_inner_fixed(Cursor& cursor, T& value) {
    const FixedResult result = read_fixed(cursor, inner_body_remaining_,
                                          inner_fixed_buffer_,
                                          inner_fixed_have_, value);
    if (result == FixedResult::NeedMore) {
      return Status::success();
    }
    if (result == FixedResult::Boundary) {
      ErrorDetail error = make_error(
          ErrorKind::RecordBodyTooShort, inner_record_start_,
          static_cast<std::uint8_t>(Opcode::Chunk),
          "inner record body is shorter than fixed field",
          inner_length_offset_);
      error.inner_opcode = inner_opcode_;
      return reject(std::move(error));
    }
    return Status::success();
  }

  void finish_inner_record() {
    inner_top_ = InnerTop::Prefix;
    inner_prefix_have_ = 0;
    inner_fixed_have_ = 0;
    inner_blob_.reset();
    inner_phase_ = BodyPhase::Start;
  }

  Status finish_inner_schema() {
    if (inner_body_remaining_ != 0) {
      return inner_layout_error("inner Schema has trailing bytes");
    }
    pending_schemas_.insert_or_assign(schema_.id,
                                     SchemaState{schema_.id, schema_.name});
    handler_.on_schema(schema_);
    finish_inner_record();
    return Status::success();
  }

  Status finish_inner_channel() {
    if (inner_body_remaining_ != 0) {
      return inner_layout_error("inner Channel has trailing bytes");
    }
    pending_channels_.insert_or_assign(
        channel_.id,
        ChannelState{channel_.id, channel_.schema_id, channel_.topic,
                     channel_.message_encoding});
    handler_.on_channel(channel_);
    finish_inner_record();
    return Status::success();
  }

  Status finish_inner_message() {
    if (inner_body_remaining_ != 0) {
      return inner_layout_error("inner Message has trailing bytes");
    }
    message_.chunk_offset = chunk_.offset;
    message_.inside_chunk = true;
    if (find_channel(message_.channel_id) == nullptr) {
      ErrorDetail error = make_error(
          ErrorKind::UnregisteredChannel, inner_record_start_,
          static_cast<std::uint8_t>(Opcode::Chunk),
          "inner Message references unregistered channel_id",
          inner_body_start_);
      error.inner_opcode = static_cast<std::uint8_t>(Opcode::Message);
      error.actual = message_.channel_id;
      return reject(std::move(error));
    }
    handler_.on_message(message_);
    message_.data.clear();
    finish_inner_record();
    return Status::success();
  }

  Status inner_layout_error(const char* message) {
    ErrorDetail error = make_error(
        ErrorKind::InvalidRecordLayout, inner_record_start_,
        static_cast<std::uint8_t>(Opcode::Chunk), message,
        inner_length_offset_);
    error.inner_opcode = inner_opcode_;
    return reject(std::move(error));
  }

  Status step_inner_body(Cursor& cursor) {
    switch (inner_phase_) {
      case BodyPhase::SkipBody: {
        const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(
            {cursor.remaining(), inner_body_remaining_,
             static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())}));
        cursor.advance(take);
        inner_body_remaining_ -= take;
        if (inner_body_remaining_ == 0) {
          if (!is_known_opcode(inner_opcode_)) {
            handler_.on_unknown_record(
                UnknownRecordEvent{inner_opcode_, inner_record_start_,
                                    inner_record_length_});
          }
          finish_inner_record();
        }
        return Status::success();
      }

      case BodyPhase::SchemaId: {
        std::uint16_t value = 0;
        Status status = read_inner_fixed(cursor, value);
        if (!status.ok() || inner_fixed_have_ != 0) return status;
        schema_.id = value;
        inner_phase_ = BodyPhase::SchemaName;
        return Status::success();
      }
      case BodyPhase::SchemaName:
        if (!inner_blob_.active) {
          inner_blob_.arm_string(schema_.name, cursor.absolute());
        }
        if (Status status = advance_inner_blob(cursor); !status.ok()) return status;
        if (inner_blob_.active) return Status::success();
        inner_phase_ = BodyPhase::SchemaEncoding;
        return Status::success();
      case BodyPhase::SchemaEncoding:
        if (!inner_blob_.active) {
          inner_blob_.arm_string(schema_.encoding, cursor.absolute());
        }
        if (Status status = advance_inner_blob(cursor); !status.ok()) return status;
        if (inner_blob_.active) return Status::success();
        inner_phase_ = BodyPhase::SchemaData;
        return Status::success();
      case BodyPhase::SchemaData:
        if (!inner_blob_.active) {
          inner_blob_.arm_bytes(schema_.data, cursor.absolute());
        }
        if (Status status = advance_inner_blob(cursor); !status.ok()) return status;
        if (inner_blob_.active) return Status::success();
        return finish_inner_schema();

      case BodyPhase::ChannelId: {
        std::uint16_t value = 0;
        Status status = read_inner_fixed(cursor, value);
        if (!status.ok() || inner_fixed_have_ != 0) return status;
        channel_.id = value;
        inner_phase_ = BodyPhase::ChannelSchemaId;
        return Status::success();
      }
      case BodyPhase::ChannelSchemaId: {
        std::uint16_t value = 0;
        Status status = read_inner_fixed(cursor, value);
        if (!status.ok() || inner_fixed_have_ != 0) return status;
        channel_.schema_id = value;
        inner_phase_ = BodyPhase::ChannelTopic;
        return Status::success();
      }
      case BodyPhase::ChannelTopic:
        if (!inner_blob_.active) {
          inner_blob_.arm_string(channel_.topic, cursor.absolute());
        }
        if (Status status = advance_inner_blob(cursor); !status.ok()) return status;
        if (inner_blob_.active) return Status::success();
        inner_phase_ = BodyPhase::ChannelMessageEncoding;
        return Status::success();
      case BodyPhase::ChannelMessageEncoding:
        if (!inner_blob_.active) {
          inner_blob_.arm_string(channel_.message_encoding, cursor.absolute());
        }
        if (Status status = advance_inner_blob(cursor); !status.ok()) return status;
        if (inner_blob_.active) return Status::success();
        inner_phase_ = BodyPhase::ChannelMetadataCount;
        return Status::success();
      case BodyPhase::ChannelMetadataCount: {
        std::uint32_t value = 0;
        Status status = read_inner_fixed(cursor, value);
        if (!status.ok() || inner_fixed_have_ != 0) return status;
        inner_metadata_count_ = value;
        inner_metadata_seen_ = 0;
        inner_phase_ = inner_metadata_count_ == 0
                           ? BodyPhase::Start
                           : BodyPhase::ChannelMetadataKey;
        if (inner_metadata_count_ == 0) {
          return finish_inner_channel();
        }
        return Status::success();
      }
      case BodyPhase::ChannelMetadataKey:
        if (!inner_blob_.active) {
          inner_metadata_key_.clear();
          inner_blob_.arm_string(inner_metadata_key_, cursor.absolute());
        }
        if (Status status = advance_inner_blob(cursor); !status.ok()) return status;
        if (inner_blob_.active) return Status::success();
        inner_phase_ = BodyPhase::ChannelMetadataValue;
        return Status::success();
      case BodyPhase::ChannelMetadataValue:
        if (!inner_blob_.active) {
          inner_metadata_value_.clear();
          inner_blob_.arm_string(inner_metadata_value_, cursor.absolute());
        }
        if (Status status = advance_inner_blob(cursor); !status.ok()) return status;
        if (inner_blob_.active) return Status::success();
        channel_.metadata.push_back(ChannelMetadataEntry{
            std::move(inner_metadata_key_), std::move(inner_metadata_value_)});
        ++inner_metadata_seen_;
        if (inner_metadata_seen_ == inner_metadata_count_) {
          return finish_inner_channel();
        }
        inner_phase_ = BodyPhase::ChannelMetadataKey;
        return Status::success();

      case BodyPhase::MessageChannelId: {
        std::uint16_t value = 0;
        Status status = read_inner_fixed(cursor, value);
        if (!status.ok() || inner_fixed_have_ != 0) return status;
        message_.channel_id = value;
        inner_phase_ = BodyPhase::MessageSequence;
        return Status::success();
      }
      case BodyPhase::MessageSequence: {
        std::uint32_t value = 0;
        Status status = read_inner_fixed(cursor, value);
        if (!status.ok() || inner_fixed_have_ != 0) return status;
        message_.sequence = value;
        inner_phase_ = BodyPhase::MessageLogTime;
        return Status::success();
      }
      case BodyPhase::MessageLogTime: {
        std::uint64_t value = 0;
        Status status = read_inner_fixed(cursor, value);
        if (!status.ok() || inner_fixed_have_ != 0) return status;
        message_.log_time = value;
        inner_phase_ = BodyPhase::MessagePublishTime;
        return Status::success();
      }
      case BodyPhase::MessagePublishTime: {
        std::uint64_t value = 0;
        Status status = read_inner_fixed(cursor, value);
        if (!status.ok() || inner_fixed_have_ != 0) return status;
        message_.publish_time = value;
        inner_phase_ = BodyPhase::MessageData;
        return Status::success();
      }
      case BodyPhase::MessageData:
        if (!inner_blob_.active) {
          inner_blob_.arm_bytes(message_.data, cursor.absolute());
        }
        if (Status status = advance_inner_blob(cursor); !status.ok()) return status;
        if (inner_blob_.active) return Status::success();
        return finish_inner_message();

      default:
        return inner_layout_error("unsupported inner body phase");
    }
  }

  Status finish_chunk() {
    if (inner_top_ != InnerTop::Prefix || inner_prefix_have_ != 0) {
      ErrorDetail error = make_error(
          ErrorKind::InnerRecordTruncated, inner_record_start_,
          static_cast<std::uint8_t>(Opcode::Chunk),
          "Chunk payload ends inside an inner record", inner_length_offset_);
      error.inner_opcode = inner_opcode_;
      return reject(std::move(error));
    }

    const std::uint32_t actual_crc = crc32_finish(chunk_crc_);
    chunk_.actual_crc = actual_crc;
    if (actual_crc != chunk_.expected_crc) {
      pending_schemas_.clear();
      pending_channels_.clear();
      ErrorDetail error = make_error(
          ErrorKind::CrcMismatch, chunk_.offset,
          static_cast<std::uint8_t>(Opcode::Chunk),
          "uncompressed Chunk payload CRC32 mismatch", chunk_crc_offset_);
      error.expected = chunk_.expected_crc;
      error.actual = actual_crc;
      return reject(std::move(error));
    }

    for (auto& [id, schema] : pending_schemas_) {
      schemas_.insert_or_assign(id, std::move(schema));
    }
    for (auto& [id, channel] : pending_channels_) {
      channels_.insert_or_assign(id, std::move(channel));
    }
    pending_schemas_.clear();
    pending_channels_.clear();
    handler_.on_chunk_end(chunk_);
    return finish_record();
  }

  // Top-level stream position and prefix reassembly.
  std::uint64_t seen_ = 0;
  bool failed_ = false;
  ErrorDetail last_error_;
  TopState top_ = TopState::LeadingMagic;
  std::uint8_t magic_have_ = 0;
  std::uint64_t magic_start_ = 0;

  std::uint8_t prefix_buffer_[kRecordPrefixSize]{};
  std::size_t prefix_have_ = 0;
  std::uint64_t record_start_ = 0;
  std::uint64_t length_offset_ = 0;
  std::uint64_t body_start_ = 0;
  std::uint64_t record_length_ = 0;
  std::uint64_t body_remaining_ = 0;
  std::uint8_t opcode_ = 0;
  bool header_seen_ = false;

  BodyPhase phase_ = BodyPhase::Start;
  std::uint8_t fixed_buffer_[8]{};
  std::size_t fixed_have_ = 0;
  BlobState blob_;
  std::uint32_t metadata_count_ = 0;
  std::uint32_t metadata_seen_ = 0;
  std::uint32_t map_count_ = 0;
  std::uint32_t map_seen_ = 0;
  std::uint16_t map_key_u16_ = 0;
  std::string metadata_key_;
  std::string metadata_value_;

  HeaderEvent header_;
  SchemaEvent schema_;
  ChannelEvent channel_;
  MessageEvent message_;
  AttachmentEvent attachment_;
  DataEndEvent data_end_;
  FooterEvent footer_;
  StatisticsEvent statistics_;
  SummaryOffsetEvent summary_offset_;
  ChunkEvent chunk_;

  std::unordered_map<std::uint16_t, SchemaState> schemas_;
  std::unordered_map<std::uint16_t, ChannelState> channels_;
  std::unordered_map<std::uint16_t, SchemaState> pending_schemas_;
  std::unordered_map<std::uint16_t, ChannelState> pending_channels_;

  std::uint32_t chunk_crc_ = 0xFFFFFFFFU;
  std::uint64_t chunk_payload_seen_ = 0;
  std::uint64_t chunk_crc_offset_ = 0;
  std::uint64_t chunk_compressed_size_offset_ = 0;

  InnerTop inner_top_ = InnerTop::Prefix;
  std::uint8_t inner_prefix_[kRecordPrefixSize]{};
  std::size_t inner_prefix_have_ = 0;
  std::uint64_t inner_record_start_ = 0;
  std::uint64_t inner_length_offset_ = 0;
  std::uint64_t inner_body_start_ = 0;
  std::uint64_t inner_body_remaining_ = 0;
  std::uint64_t inner_record_length_ = 0;
  std::uint8_t inner_opcode_ = 0;
  BodyPhase inner_phase_ = BodyPhase::Start;
  std::uint8_t inner_fixed_buffer_[8]{};
  std::size_t inner_fixed_have_ = 0;
  BlobState inner_blob_;
  std::uint32_t inner_metadata_count_ = 0;
  std::uint32_t inner_metadata_seen_ = 0;
  std::uint32_t inner_map_count_ = 0;
  std::uint32_t inner_map_seen_ = 0;
  std::uint16_t inner_map_key_u16_ = 0;
  std::string inner_metadata_key_;
  std::string inner_metadata_value_;
};

Parser::Parser(EventHandler& handler, Options options)
    : impl_(std::make_unique<Impl>(handler, std::move(options))) {}

Parser::~Parser() = default;
Parser::Parser(Parser&&) noexcept = default;
Parser& Parser::operator=(Parser&&) noexcept = default;

Status Parser::feed(std::span<const std::uint8_t> bytes) {
  return impl_->feed(bytes);
}

Status Parser::finish() { return impl_->finish(); }

void Parser::reset() {
  impl_ = std::make_unique<Impl>(impl_->handler_, impl_->options_);
}

bool Parser::failed() const noexcept { return impl_->failed(); }
const ErrorDetail& Parser::last_error() const noexcept {
  return impl_->last_error();
}
std::uint64_t Parser::bytes_seen() const noexcept {
  return impl_->bytes_seen();
}
std::size_t Parser::committed_channel_count() const noexcept {
  return impl_->committed_channel_count();
}
std::optional<RegisteredChannel> Parser::committed_channel(
    std::uint16_t id) const {
  return impl_->committed_channel(id);
}

const char* error_kind_name(ErrorKind kind) noexcept {
  switch (kind) {
    case ErrorKind::Ok:
      return "Ok";
    case ErrorKind::MagicMismatch:
      return "MagicMismatch";
    case ErrorKind::TrailingMagicMismatch:
      return "TrailingMagicMismatch";
    case ErrorKind::TruncatedStream:
      return "TruncatedStream";
    case ErrorKind::RecordHeaderTruncated:
      return "RecordHeaderTruncated";
    case ErrorKind::RecordLengthOverflow:
      return "RecordLengthOverflow";
    case ErrorKind::RecordBodyTooShort:
      return "RecordBodyTooShort";
    case ErrorKind::InvalidRecordLayout:
      return "InvalidRecordLayout";
    case ErrorKind::InvalidUtf8:
      return "InvalidUtf8";
    case ErrorKind::UnexpectedFirstRecord:
      return "UnexpectedFirstRecord";
    case ErrorKind::UnexpectedTrailingBytes:
      return "UnexpectedTrailingBytes";
    case ErrorKind::ChunkBounds:
      return "ChunkBounds";
    case ErrorKind::InnerRecordOverflow:
      return "InnerRecordOverflow";
    case ErrorKind::InnerRecordTruncated:
      return "InnerRecordTruncated";
    case ErrorKind::CrcMismatch:
      return "CrcMismatch";
    case ErrorKind::UnsupportedCompression:
      return "UnsupportedCompression";
    case ErrorKind::UnregisteredChannel:
      return "UnregisteredChannel";
    case ErrorKind::UnsupportedOpcodeLayout:
      return "UnsupportedOpcodeLayout";
    case ErrorKind::ParserAlreadyFailed:
      return "ParserAlreadyFailed";
  }
  return "UnknownError";
}

const char* opcode_name(std::uint8_t opcode) noexcept {
  switch (static_cast<Opcode>(opcode)) {
    case Opcode::Reserved:
      return "Reserved";
    case Opcode::Header:
      return "Header";
    case Opcode::Footer:
      return "Footer";
    case Opcode::Schema:
      return "Schema";
    case Opcode::Channel:
      return "Channel";
    case Opcode::Message:
      return "Message";
    case Opcode::Chunk:
      return "Chunk";
    case Opcode::MessageIndex:
      return "MessageIndex";
    case Opcode::ChunkIndex:
      return "ChunkIndex";
    case Opcode::Attachment:
      return "Attachment";
    case Opcode::AttachmentIndex:
      return "AttachmentIndex";
    case Opcode::Statistics:
      return "Statistics";
    case Opcode::Metadata:
      return "Metadata";
    case Opcode::MetadataIndex:
      return "MetadataIndex";
    case Opcode::SummaryOffset:
      return "SummaryOffset";
    case Opcode::DataEnd:
      return "DataEnd";
  }
  if (opcode == kDataEndLegacyOpcode) {
    return "DataEndLegacy";
  }
  return "Unknown";
}

std::uint32_t crc32_ieee(std::span<const std::uint8_t> data,
                         std::uint32_t initial) noexcept {
  std::uint32_t crc = initial;
  crc32_update(crc, data);
  return crc32_finish(crc);
}

}  // namespace mcap_stream
