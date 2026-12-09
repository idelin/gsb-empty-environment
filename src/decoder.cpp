#include "miniseed/decoder.hpp"

#include <bit>
#include <cstring>

namespace mseed {

namespace {

std::uint16_t load_u16(const std::uint8_t* p, bool little) noexcept {
  if (little) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
  }
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t load_u32(const std::uint8_t* p, bool little) noexcept {
  if (little) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
  }
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

std::uint64_t load_u64(const std::uint8_t* p, bool little) noexcept {
  if (little) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
      value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return value;
  }
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(p[i]) << (8 * (7 - i));
  }
  return value;
}

double load_f64(const std::uint8_t* p, bool little) noexcept {
  return std::bit_cast<double>(load_u64(p, little));
}

std::int8_t as_i8(std::uint8_t value) noexcept {
  return std::bit_cast<std::int8_t>(value);
}

std::int32_t sign_extend(std::uint32_t raw, unsigned bits) noexcept {
  if (bits == 32U) {
    return std::bit_cast<std::int32_t>(raw);
  }
  const std::uint32_t modulus = 1U << bits;
  std::uint32_t value = raw & (modulus - 1U);
  if ((value & (1U << (bits - 1U))) != 0U) {
    value |= ~(modulus - 1U);
  }
  return std::bit_cast<std::int32_t>(value);
}

bool is_leap_year(std::uint16_t year) noexcept {
  return (year % 400U == 0U) || ((year % 4U == 0U) && (year % 100U != 0U));
}

std::uint16_t days_in_year(std::uint16_t year) noexcept {
  return is_leap_year(year) ? 366U : 365U;
}

bool valid_b_time(const std::uint8_t* p, bool little) noexcept {
  const std::uint16_t year = load_u16(p, little);
  const std::uint16_t day = load_u16(p + 2, little);
  const std::uint16_t tenth_milli = load_u16(p + 8, little);
  if (year < 1U || year > 9999U) {
    return false;
  }
  if (day < 1U || day > days_in_year(year)) {
    return false;
  }
  if (p[4] > 23U || p[5] > 59U || p[6] > 60U) {
    return false;
  }
  return tenth_milli <= 9999U;
}

double sample_rate_from_factors(std::int16_t factor, std::int16_t multiplier) noexcept {
  if (factor > 0 && multiplier > 0) {
    return static_cast<double>(factor) * static_cast<double>(multiplier);
  }
  if (factor > 0 && multiplier < 0) {
    return static_cast<double>(factor) / static_cast<double>(-multiplier);
  }
  if (factor < 0 && multiplier > 0) {
    return static_cast<double>(multiplier) / static_cast<double>(-factor);
  }
  if (factor < 0 && multiplier < 0) {
    return static_cast<double>(-multiplier) / static_cast<double>(-factor);
  }
  return 0.0;
}

void copy_ascii(char* destination, std::size_t capacity,
                const std::uint8_t* source, std::size_t length) noexcept {
  const std::size_t copied = length < capacity - 1U ? length : capacity - 1U;
  std::memcpy(destination, source, copied);
  destination[copied] = '\0';
}

void trim_right_spaces(char* value) noexcept {
  std::size_t length = std::strlen(value);
  while (length > 0U && value[length - 1U] == ' ') {
    --length;
  }
  value[length] = '\0';
}

}  // namespace

const char* errorCodeName(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::None: return "None";
    case ErrorCode::TruncatedInput: return "TruncatedInput";
    case ErrorCode::BadQualityIndicator: return "BadQualityIndicator";
    case ErrorCode::BadDateTime: return "BadDateTime";
    case ErrorCode::BadRecordLengthExponent: return "BadRecordLengthExponent";
    case ErrorCode::MissingBlockette1000: return "MissingBlockette1000";
    case ErrorCode::BadBlocketteOffset: return "BadBlocketteOffset";
    case ErrorCode::BlocketteCycle: return "BlocketteCycle";
    case ErrorCode::BlocketteOutOfRange: return "BlocketteOutOfRange";
    case ErrorCode::InvalidWordOrder: return "InvalidWordOrder";
    case ErrorCode::UnknownEncoding: return "UnknownEncoding";
    case ErrorCode::InvalidSteimCode: return "InvalidSteimCode";
    case ErrorCode::SampleCountMismatch: return "SampleCountMismatch";
    case ErrorCode::SteimCheckMismatch: return "SteimCheckMismatch";
    case ErrorCode::InvalidArgument: return "InvalidArgument";
  }
  return "Unknown";
}

Decoder::Decoder(EventSink& sink, Options options) noexcept
    : sink_(sink), options_(options) {}

bool Decoder::fail(ErrorCode code, std::uint64_t offset, const char* message) noexcept {
  error_ = Error{code, offset, record_index_, message};
  failed_ = true;
  return false;
}

void Decoder::resetRecordState() noexcept {
  info_ = RecordInfo{};
  decoded_sample_count_ = 0;
  steim_acc_bits_ = 0;
  steim_ric_bits_ = 0;
  steim_ric_offset_ = 0;
}

void Decoder::reset() noexcept {
  failed_ = false;
  error_ = Error{};
  total_fed_ = 0;
  record_start_ = 0;
  record_index_ = 0;
  have_ = 0;
  std::memset(record_buffer_, 0, sizeof(record_buffer_));
  batch_ = SampleBatch{};
  resetRecordState();
}

Status Decoder::feed(const std::uint8_t* data, std::size_t size) noexcept {
  if (failed_) {
    return Status::Error;
  }
  if (data == nullptr && size != 0) {
    fail(ErrorCode::InvalidArgument, total_fed_, "null input buffer");
    return Status::Error;
  }

  total_fed_ += size;
  std::size_t input_position = 0;

  while (input_position < size) {
    if (have_ >= kMaxRecordLength) {
      fail(ErrorCode::TruncatedInput, record_start_ + have_,
           "record assembly buffer is full without a complete record");
      return Status::Error;
    }

    const std::size_t room = static_cast<std::size_t>(kMaxRecordLength - have_);
    const std::size_t take = size - input_position < room
                                 ? size - input_position
                                 : room;
    std::memcpy(record_buffer_ + have_, data + input_position, take);
    have_ = static_cast<std::uint16_t>(have_ + take);
    input_position += take;

    while (true) {
      const PumpResult result = pumpOnce();
      if (result == PumpResult::NeedMore) {
        break;
      }
      if (result == PumpResult::Fatal) {
        return Status::Error;
      }

      const std::uint32_t used = info_.recordLength;
      if (have_ > used) {
        std::memmove(record_buffer_, record_buffer_ + used, have_ - used);
      }
      have_ = static_cast<std::uint16_t>(have_ - used);
      record_start_ += used;
      ++record_index_;
      resetRecordState();
    }
  }

  return Status::Ok;
}

Status Decoder::finish() noexcept {
  if (failed_) {
    return Status::Error;
  }

  while (true) {
    const PumpResult result = pumpOnce();
    if (result != PumpResult::Processed) {
      break;
    }
    const std::uint32_t used = info_.recordLength;
    if (have_ > used) {
      std::memmove(record_buffer_, record_buffer_ + used, have_ - used);
    }
    have_ = static_cast<std::uint16_t>(have_ - used);
    record_start_ += used;
    ++record_index_;
    resetRecordState();
  }

  if (failed_) {
    return Status::Error;
  }
  if (have_ != 0) {
    fail(ErrorCode::TruncatedInput, record_start_ + have_,
         "end of input reached inside miniSEED record");
    return Status::Error;
  }
  return Status::Ok;
}

Decoder::PumpResult Decoder::pumpOnce() noexcept {
  if (have_ < 48U) {
    return PumpResult::NeedMore;
  }
  if (!parseFixedHeader()) {
    return PumpResult::Fatal;
  }
  const ChainResult chain = walkChain(false);
  if (chain == ChainResult::Fatal) {
    return PumpResult::Fatal;
  }
  if (chain == ChainResult::NeedMore || info_.recordLength == 0U ||
      have_ < info_.recordLength) {
    return PumpResult::NeedMore;
  }
  if (!emitAndDecodeRecord()) {
    return PumpResult::Fatal;
  }
  return PumpResult::Processed;
}

bool Decoder::parseFixedHeader() noexcept {
  const std::uint8_t* header = record_buffer_;

  const bool big_offset_plausible = [&] {
    const std::uint16_t value = load_u16(header + 46, false);
    return value >= 48U && value <= kMaxRecordLength;
  }();
  const bool little_offset_plausible = [&] {
    const std::uint16_t value = load_u16(header + 46, true);
    return value >= 48U && value <= kMaxRecordLength;
  }();
  const bool big_time_valid = valid_b_time(header + 20, false);
  const bool little_time_valid = valid_b_time(header + 20, true);

  bool little_endian;
  if (big_offset_plausible && big_time_valid &&
      (!little_offset_plausible || !little_time_valid)) {
    little_endian = false;
  } else if (little_offset_plausible && little_time_valid &&
             (!big_offset_plausible || !big_time_valid)) {
    little_endian = true;
  } else if (big_offset_plausible && little_offset_plausible &&
             big_time_valid && little_time_valid) {
    little_endian = false;
  } else if (big_offset_plausible && big_time_valid) {
    little_endian = false;
  } else if (little_offset_plausible && little_time_valid) {
    little_endian = true;
  } else {
    little_endian = header[46] != 0U && header[47] == 0U;
  }

  info_ = RecordInfo{};
  info_.streamOffset = record_start_;
  info_.recordIndex = record_index_;
  info_.endian = little_endian ? Endian::Little : Endian::Big;

  if (header[6] != 'D' && header[6] != 'R' && header[6] != 'Q' &&
      header[6] != 'M') {
    return fail(ErrorCode::BadQualityIndicator, record_start_ + 6U,
               "invalid miniSEED data quality indicator");
  }
  info_.identity.quality = static_cast<char>(header[6]);

  copy_ascii(info_.identity.sequence, sizeof(info_.identity.sequence), header, 6);
  copy_ascii(info_.identity.station, sizeof(info_.identity.station), header + 8, 5);
  copy_ascii(info_.identity.location, sizeof(info_.identity.location), header + 13, 2);
  copy_ascii(info_.identity.channel, sizeof(info_.identity.channel), header + 15, 3);
  copy_ascii(info_.identity.network, sizeof(info_.identity.network), header + 18, 2);
  trim_right_spaces(info_.identity.station);
  trim_right_spaces(info_.identity.location);
  trim_right_spaces(info_.identity.channel);
  trim_right_spaces(info_.identity.network);

  info_.time.year = load_u16(header + 20, little_endian);
  info_.time.dayOfYear = load_u16(header + 22, little_endian);
  info_.time.hour = header[24];
  info_.time.minute = header[25];
  info_.time.second = header[26];
  info_.time.tenthMilli = load_u16(header + 28, little_endian);

  if (info_.time.year < 1U || info_.time.year > 9999U) {
    return fail(ErrorCode::BadDateTime, record_start_ + 20U, "invalid BTime year");
  }
  if (info_.time.dayOfYear < 1U ||
      info_.time.dayOfYear > days_in_year(info_.time.year)) {
    return fail(ErrorCode::BadDateTime, record_start_ + 22U, "invalid BTime day-of-year");
  }
  if (info_.time.hour > 23U) {
    return fail(ErrorCode::BadDateTime, record_start_ + 24U, "invalid BTime hour");
  }
  if (info_.time.minute > 59U) {
    return fail(ErrorCode::BadDateTime, record_start_ + 25U, "invalid BTime minute");
  }
  if (info_.time.second > 60U) {
    return fail(ErrorCode::BadDateTime, record_start_ + 26U, "invalid BTime second");
  }
  if (info_.time.tenthMilli > 9999U) {
    return fail(ErrorCode::BadDateTime, record_start_ + 28U,
                "invalid BTime fractional second");
  }

  info_.sampleCount = load_u16(header + 30, little_endian);
  info_.rateFactor = std::bit_cast<std::int16_t>(load_u16(header + 32, little_endian));
  info_.rateMultiplier =
      std::bit_cast<std::int16_t>(load_u16(header + 34, little_endian));
  info_.activityFlags = header[36];
  info_.ioClockFlags = header[37];
  info_.dataQualityFlags = header[38];
  info_.blocketteCount = header[39];
  info_.timeCorrection =
      std::bit_cast<std::int32_t>(load_u32(header + 40, little_endian));
  info_.dataOffset = load_u16(header + 44, little_endian);
  info_.firstBlocketteOffset = load_u16(header + 46, little_endian);
  info_.sampleRate =
      sample_rate_from_factors(info_.rateFactor, info_.rateMultiplier);

  if (info_.dataOffset < 48U || info_.dataOffset > kMaxRecordLength) {
    return fail(ErrorCode::BlocketteOutOfRange, record_start_ + 44U,
                "data offset is outside the supported record");
  }
  if (info_.firstBlocketteOffset < 48U ||
      info_.firstBlocketteOffset >= info_.dataOffset) {
    return fail(ErrorCode::BadBlocketteOffset, record_start_ + 46U,
                "first blockette offset is outside the header region");
  }
  return true;
}

int Decoder::scoreChainTarget(std::uint16_t offset) const noexcept {
  if (static_cast<std::uint32_t>(offset) + 4U > have_) {
    return -1;
  }
  const bool little = info_.endian == Endian::Little;
  const std::uint16_t type = load_u16(record_buffer_ + offset, little);
  return (type >= 100U && type <= 2000U) ? 1 : 0;
}

Decoder::ChainResult Decoder::walkChain(bool emit_events) noexcept {
  const bool little = info_.endian == Endian::Little;
  std::uint16_t pos = info_.firstBlocketteOffset;
  ChainMode mode = options_.chain_mode;
  std::uint64_t visited[64]{};
  bool found_1000 = false;

  for (std::uint32_t steps = 0;; ++steps) {
    if (steps >= 1024U) {
      fail(ErrorCode::BlocketteCycle, record_start_ + pos,
           "blockette chain exceeds bounded walk or contains a cycle");
      return ChainResult::Fatal;
    }
    if (pos < 48U || pos >= info_.dataOffset) {
      fail(ErrorCode::BlocketteOutOfRange, record_start_ + pos,
           "blockette offset reaches or crosses the data start");
      return ChainResult::Fatal;
    }
    if (static_cast<std::uint32_t>(pos) + 4U > have_) {
      return ChainResult::NeedMore;
    }

    const std::uint16_t type = load_u16(record_buffer_ + pos, little);
    const std::uint16_t link = load_u16(record_buffer_ + pos + 2, little);
    const std::uint64_t position_bit = 1ULL << (pos & 63U);
    if ((visited[pos >> 6] & position_bit) != 0U) {
      fail(ErrorCode::BlocketteCycle, record_start_ + pos,
           "blockette offset chain revisits a blockette");
      return ChainResult::Fatal;
    }
    visited[pos >> 6] |= position_bit;

    BlocketteInfo blockette{};
    blockette.recordOffset = record_start_;
    blockette.recordIndex = record_index_;
    blockette.offset = pos;
    blockette.type = type;
    blockette.linkField = link;

    unsigned body_size = 4U;
    if (type == 1000U || type == 1001U) {
      body_size = 8U;
    } else if (type == 100U) {
      body_size = 12U;
    }
    if (static_cast<std::uint32_t>(pos) + body_size > have_) {
      return ChainResult::NeedMore;
    }

    if (type == 1000U) {
      blockette.has1000 = true;
      blockette.encoding = record_buffer_[pos + 4];
      blockette.wordOrder = record_buffer_[pos + 5];
      blockette.lengthExponent = record_buffer_[pos + 6];
      if (blockette.wordOrder != 0U && blockette.wordOrder != 1U) {
        fail(ErrorCode::InvalidWordOrder, record_start_ + pos + 5U,
             "blockette 1000 word order is not 0 or 1");
        return ChainResult::Fatal;
      }
      if (blockette.lengthExponent < 8U || blockette.lengthExponent > 12U) {
        fail(ErrorCode::BadRecordLengthExponent, record_start_ + pos + 6U,
             "blockette 1000 record length exponent is outside 8..12");
        return ChainResult::Fatal;
      }
      const std::uint32_t declared_length = 1U << blockette.lengthExponent;
      blockette.declaredRecordLength = static_cast<std::uint16_t>(declared_length);
      info_.blockette1000Offset = pos;
      info_.encodingCode = blockette.encoding;
      info_.recordLengthExponent = blockette.lengthExponent;
      info_.recordLength = declared_length;
      found_1000 = true;
    } else if (type == 1001U) {
      blockette.has1001 = true;
      blockette.timingQuality = record_buffer_[pos + 4];
      blockette.microsecondOffset = as_i8(record_buffer_[pos + 5]);
      blockette.frameCount = record_buffer_[pos + 7];
    } else if (type == 100U) {
      blockette.has100 = true;
      blockette.sampleRate = load_f64(record_buffer_ + pos + 4, little);
      info_.sampleRate = blockette.sampleRate;
    }

    std::uint16_t next = 0;
    bool offset_link = false;
    bool terminated = false;

    if (link == 0U) {
      terminated = true;
    } else {
      const std::uint32_t length_next = static_cast<std::uint32_t>(pos) + link;
      bool length_candidate = link >= 4U &&
                              length_next <= kMaxRecordLength &&
                              length_next <= info_.dataOffset;
      bool offset_candidate = link >= 48U && link > pos && link < info_.dataOffset;
      if (offset_candidate) {
        const std::uint16_t target = link;
        if ((visited[target >> 6] & (1ULL << (target & 63U))) != 0U) {
          offset_candidate = false;
        }
      }

      if (mode == ChainMode::Offset) {
        if (!offset_candidate) {
          fail(ErrorCode::BadBlocketteOffset, record_start_ + pos + 2U,
               "offset-linked blockette pointer is backward, cyclic, or out of range");
          return ChainResult::Fatal;
        }
        next = link;
        offset_link = true;
      } else if (mode == ChainMode::Length) {
        if (!length_candidate) {
          fail(ErrorCode::BadBlocketteOffset, record_start_ + pos + 2U,
               "blockette length advances outside the header region");
          return ChainResult::Fatal;
        }
        next = static_cast<std::uint16_t>(length_next);
        offset_link = false;
      } else if (offset_candidate && !length_candidate) {
        mode = ChainMode::Offset;
        next = link;
        offset_link = true;
      } else if (length_candidate && !offset_candidate) {
        mode = ChainMode::Length;
        next = static_cast<std::uint16_t>(length_next);
        offset_link = false;
      } else if (offset_candidate && length_candidate) {
        const int offset_score = scoreChainTarget(link);
        const int length_score = scoreChainTarget(static_cast<std::uint16_t>(length_next));
        if (offset_score > length_score) {
          mode = ChainMode::Offset;
          next = link;
          offset_link = true;
        } else {
          mode = ChainMode::Length;
          next = static_cast<std::uint16_t>(length_next);
          offset_link = false;
        }
      } else {
        fail(ErrorCode::BlocketteOutOfRange, record_start_ + pos + 2U,
             "blockette link is neither a valid length nor a valid offset");
        return ChainResult::Fatal;
      }
    }

    blockette.nextOffset = next;
    blockette.linkIsOffset = offset_link;
    if (emit_events) {
      sink_.onBlockette(blockette);
    }

    if (terminated) {
      break;
    }
    if (mode == ChainMode::Length && next == info_.dataOffset) {
      break;
    }
    pos = next;
  }

  if (!found_1000) {
    fail(ErrorCode::MissingBlockette1000, record_start_ + info_.dataOffset,
         "miniSEED record has no blockette 1000");
    return ChainResult::Fatal;
  }
  if (info_.recordLength < info_.dataOffset) {
    fail(ErrorCode::BlocketteOutOfRange, record_start_ + 44U,
         "data offset is beyond the blockette 1000 record length");
    return ChainResult::Fatal;
  }
  info_.payloadLength = info_.recordLength - info_.dataOffset;
  return ChainResult::Ok;
}

bool Decoder::emitAndDecodeRecord() noexcept {
  sink_.onRecord(info_);
  if (walkChain(true) != ChainResult::Ok) {
    return false;
  }
  if (!decodeFixedSamples()) {
    return false;
  }
  return decodeSteim();
}

void Decoder::emitInt32Slice(std::uint32_t base, std::uint32_t count,
                             std::uint64_t source_offset,
                             std::uint8_t encoding) noexcept {
  WaveSlice slice{};
  slice.streamOffset = source_offset;
  slice.recordOffset = record_start_;
  slice.recordIndex = record_index_;
  slice.sampleIndexBase = base;
  slice.sampleCount = count;
  slice.isDouble = false;
  slice.encodingCode = encoding;
  slice.int32Samples = batch_.int32;
  sink_.onWave(slice);
}

void Decoder::emitFloat64Slice(std::uint32_t base, std::uint32_t count,
                              std::uint64_t source_offset,
                              std::uint8_t encoding) noexcept {
  WaveSlice slice{};
  slice.streamOffset = source_offset;
  slice.recordOffset = record_start_;
  slice.recordIndex = record_index_;
  slice.sampleIndexBase = base;
  slice.sampleCount = count;
  slice.isDouble = true;
  slice.encodingCode = encoding;
  slice.float64Samples = batch_.float64;
  sink_.onWave(slice);
}

bool Decoder::decodeFixedSamples() noexcept {
  const std::uint8_t encoding = info_.encodingCode;
  if (encoding == 6U || encoding == 7U) {
    return true;
  }

  const bool little = info_.endian == Endian::Little;
  const std::uint32_t count = info_.sampleCount;
  const std::uint32_t data_offset = info_.dataOffset;
  const std::uint32_t payload = info_.payloadLength;

  if (encoding == 1U) {
    const std::uint64_t required = static_cast<std::uint64_t>(count) * 2U;
    if (required > payload) {
      return fail(ErrorCode::TruncatedInput,
                  record_start_ + data_offset + required,
                  "truncated INT16 waveform payload");
    }
    constexpr std::uint32_t chunk = 128U;
    for (std::uint32_t base = 0; base < count; base += chunk) {
      const std::uint32_t n = count - base < chunk ? count - base : chunk;
      for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t byte_offset = data_offset + (base + i) * 2U;
        batch_.int32[i] =
            std::bit_cast<std::int16_t>(load_u16(record_buffer_ + byte_offset, little));
      }
      emitInt32Slice(base, n, record_start_ + data_offset + base * 2U, encoding);
    }
    return true;
  }

  if (encoding == 3U) {
    const std::uint64_t required = static_cast<std::uint64_t>(count) * 4U;
    if (required > payload) {
      return fail(ErrorCode::TruncatedInput,
                  record_start_ + data_offset + required,
                  "truncated INT32 waveform payload");
    }
    constexpr std::uint32_t chunk = 128U;
    for (std::uint32_t base = 0; base < count; base += chunk) {
      const std::uint32_t n = count - base < chunk ? count - base : chunk;
      for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t byte_offset = data_offset + (base + i) * 4U;
        batch_.int32[i] =
            std::bit_cast<std::int32_t>(load_u32(record_buffer_ + byte_offset, little));
      }
      emitInt32Slice(base, n, record_start_ + data_offset + base * 4U, encoding);
    }
    return true;
  }

  if (encoding == 4U) {
    const std::uint64_t required = static_cast<std::uint64_t>(count) * 4U;
    if (required > payload) {
      return fail(ErrorCode::TruncatedInput,
                  record_start_ + data_offset + required,
                  "truncated FLOAT32 waveform payload");
    }
    constexpr std::uint32_t chunk = 128U;
    for (std::uint32_t base = 0; base < count; base += chunk) {
      const std::uint32_t n = count - base < chunk ? count - base : chunk;
      for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t byte_offset = data_offset + (base + i) * 4U;
        const float value =
            std::bit_cast<float>(load_u32(record_buffer_ + byte_offset, little));
        batch_.float64[i] = static_cast<double>(value);
      }
      emitFloat64Slice(base, n, record_start_ + data_offset + base * 4U, encoding);
    }
    return true;
  }

  if (encoding == 5U) {
    const std::uint64_t required = static_cast<std::uint64_t>(count) * 8U;
    if (required > payload) {
      return fail(ErrorCode::TruncatedInput,
                  record_start_ + data_offset + required,
                  "truncated FLOAT64 waveform payload");
    }
    constexpr std::uint32_t chunk = 128U;
    for (std::uint32_t base = 0; base < count; base += chunk) {
      const std::uint32_t n = count - base < chunk ? count - base : chunk;
      for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t byte_offset = data_offset + (base + i) * 8U;
        batch_.float64[i] = load_f64(record_buffer_ + byte_offset, little);
      }
      emitFloat64Slice(base, n, record_start_ + data_offset + base * 8U, encoding);
    }
    return true;
  }

  return fail(ErrorCode::UnknownEncoding,
              record_start_ + info_.blockette1000Offset + 4U,
              "unsupported miniSEED data encoding");
}

bool Decoder::unpackSteimWord(std::uint8_t encoding, std::uint8_t control_code,
                             std::uint32_t word, std::uint64_t word_offset,
                             std::uint32_t& sample_count) noexcept {
  auto push_delta = [&](std::uint32_t raw, unsigned bits) -> bool {
    const std::int32_t delta = sign_extend(raw, bits);
    if (sample_count >= 256U) {
      return fail(ErrorCode::InvalidSteimCode, word_offset,
                  "Steim frame produced too many samples");
    }
    steim_acc_bits_ += static_cast<std::uint32_t>(delta);
    batch_.int32[sample_count++] = std::bit_cast<std::int32_t>(steim_acc_bits_);
    return true;
  };

  if (control_code == 0U) {
    return true;
  }

  if (control_code == 1U) {
    for (unsigned i = 0; i < 4U; ++i) {
      if (!push_delta((word >> (8U * i)) & 0xFFU, 8U)) {
        return false;
      }
    }
    return true;
  }

  if (encoding == 6U) {
    if (control_code == 2U) {
      for (unsigned i = 0; i < 2U; ++i) {
        if (!push_delta((word >> (16U * i)) & 0xFFFFU, 16U)) {
          return false;
        }
      }
      return true;
    }
    if (control_code == 3U) {
      return push_delta(word, 32U);
    }
    return fail(ErrorCode::InvalidSteimCode, word_offset, "invalid Steim-1 control code");
  }

  if (encoding != 7U) {
    return fail(ErrorCode::UnknownEncoding, word_offset, "not a Steim encoding");
  }

  if (control_code == 2U) {
    const std::uint8_t subcode = static_cast<std::uint8_t>(word >> 30U);
    if (subcode == 1U) {
      return push_delta(word & 0x3FFFFFFFU, 30U);
    }
    if (subcode == 2U) {
      for (unsigned i = 0; i < 2U; ++i) {
        if (!push_delta((word >> (15U * i)) & 0x7FFFU, 15U)) {
          return false;
        }
      }
      return true;
    }
    if (subcode == 3U) {
      for (unsigned i = 0; i < 3U; ++i) {
        if (!push_delta((word >> (10U * i)) & 0x03FFU, 10U)) {
          return false;
        }
      }
      return true;
    }
    return fail(ErrorCode::InvalidSteimCode, word_offset,
                "illegal Steim-2 secondary subcode for control code 2");
  }

  if (control_code == 3U) {
    const std::uint8_t subcode = static_cast<std::uint8_t>(word >> 30U);
    if (subcode == 0U) {
      static const unsigned shifts[5] = {0U, 6U, 12U, 18U, 24U};
      for (unsigned shift : shifts) {
        if (!push_delta((word >> shift) & 0x3FU, 6U)) {
          return false;
        }
      }
      return true;
    }
    if (subcode == 1U) {
      static const unsigned shifts[6] = {0U, 5U, 10U, 15U, 20U, 25U};
      for (unsigned shift : shifts) {
        if (!push_delta((word >> shift) & 0x1FU, 5U)) {
          return false;
        }
      }
      return true;
    }
    if (subcode == 2U) {
      static const unsigned shifts[7] = {0U, 4U, 8U, 12U, 16U, 20U, 24U};
      for (unsigned shift : shifts) {
        if (!push_delta((word >> shift) & 0x0FU, 4U)) {
          return false;
        }
      }
      return true;
    }
    return fail(ErrorCode::InvalidSteimCode, word_offset,
                "illegal Steim-2 secondary subcode for control code 3");
  }

  return fail(ErrorCode::InvalidSteimCode, word_offset, "invalid Steim control nibble");
}

bool Decoder::decodeSteim() noexcept {
  if (info_.encodingCode != 6U && info_.encodingCode != 7U) {
    return true;
  }

  const bool little = info_.endian == Endian::Little;
  const std::uint32_t data_offset = info_.dataOffset;
  const std::uint32_t payload = info_.payloadLength;
  if (payload == 0U || (payload % kSteimFrameBytes) != 0U) {
    return fail(ErrorCode::TruncatedInput,
                record_start_ + data_offset + (payload / kSteimFrameBytes) * kSteimFrameBytes,
                "Steim payload is not a whole number of 64-byte frames");
  }

  const std::uint32_t frame_count = payload / kSteimFrameBytes;
  decoded_sample_count_ = 0;
  steim_acc_bits_ = 0;
  steim_ric_bits_ = 0;
  steim_ric_offset_ = record_start_ + data_offset + 60U;

  for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
    const std::uint32_t frame_relative = data_offset + frame * 64U;
    const std::uint64_t frame_offset = record_start_ + frame_relative;
    const std::uint8_t* frame_bytes = record_buffer_ + frame_relative;

    std::uint32_t words[16];
    for (unsigned w = 0; w < 16U; ++w) {
      words[w] = load_u32(frame_bytes + w * 4U, little);
    }
    const std::uint32_t control = words[0];

    std::uint32_t frame_samples = 0;
    const std::uint32_t base = decoded_sample_count_;

    if (frame == 0U) {
      steim_acc_bits_ = words[1];
      batch_.int32[frame_samples++] =
          std::bit_cast<std::int32_t>(words[1]);
      steim_ric_bits_ = words[15];

      for (unsigned w = 2U; w <= 14U; ++w) {
        const std::uint8_t code = static_cast<std::uint8_t>(
            (control >> (2U * (15U - w))) & 0x3U);
        if (!unpackSteimWord(info_.encodingCode, code, words[w],
                              frame_offset + static_cast<std::uint64_t>(w) * 4U,
                              frame_samples)) {
          return false;
        }
      }
    } else {
      for (unsigned w = 1U; w <= 15U; ++w) {
        const std::uint8_t code = static_cast<std::uint8_t>(
            (control >> (2U * (15U - w))) & 0x3U);
        if (!unpackSteimWord(info_.encodingCode, code, words[w],
                             frame_offset + static_cast<std::uint64_t>(w) * 4U,
                             frame_samples)) {
          return false;
        }
      }
    }

    if (frame_samples != 0U) {
      emitInt32Slice(base, frame_samples, frame_offset, info_.encodingCode);
      decoded_sample_count_ += frame_samples;
    }
  }

  if (decoded_sample_count_ < info_.sampleCount) {
    return fail(ErrorCode::SampleCountMismatch, record_start_ + 30U,
                "Steim decoder produced fewer samples than the header declares");
  }
  if (decoded_sample_count_ > info_.sampleCount) {
    return fail(ErrorCode::SampleCountMismatch, record_start_ + 30U,
                "Steim decoder produced more samples than the header declares");
  }
  if (steim_acc_bits_ != steim_ric_bits_) {
    return fail(ErrorCode::SteimCheckMismatch, steim_ric_offset_,
                "Steim reverse integration constant does not match accumulated samples");
  }
  return true;
}
}  // namespace mseed
