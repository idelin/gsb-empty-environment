#pragma once

#include <cstddef>
#include <cstdint>

namespace mseed {

inline constexpr std::uint32_t kMinRecordLength = 256U;
inline constexpr std::uint32_t kMaxRecordLength = 4096U;
inline constexpr std::size_t kSteimFrameBytes = 64U;

enum class Status : std::uint8_t {
  Ok = 0,
  Error = 1,
};

enum class Endian : std::uint8_t {
  Big = 0,
  Little = 1,
};

enum class ChainMode : std::uint8_t {
  Auto = 0,
  Length = 1,
  Offset = 2,
};

enum class ErrorCode : std::uint16_t {
  None = 0,
  TruncatedInput = 1,
  BadQualityIndicator = 2,
  BadDateTime = 3,
  BadRecordLengthExponent = 4,
  MissingBlockette1000 = 5,
  BadBlocketteOffset = 6,
  BlocketteCycle = 7,
  BlocketteOutOfRange = 8,
  InvalidWordOrder = 9,
  UnknownEncoding = 10,
  InvalidSteimCode = 11,
  SampleCountMismatch = 12,
  SteimCheckMismatch = 13,
  InvalidArgument = 14,
};

struct Options {
  ChainMode chain_mode = ChainMode::Auto;
};

struct Error {
  ErrorCode code = ErrorCode::None;
  std::uint64_t offset = 0;
  std::uint32_t record_index = 0;
  const char* message = "";
};

struct StationIdentity {
  char sequence[7]{};
  char quality = '\0';
  char station[6]{};
  char location[3]{};
  char channel[4]{};
  char network[3]{};
};

struct BTime {
  std::uint16_t year = 0;
  std::uint16_t dayOfYear = 0;
  std::uint8_t hour = 0;
  std::uint8_t minute = 0;
  std::uint8_t second = 0;
  std::uint16_t tenthMilli = 0;
};

struct RecordInfo {
  std::uint64_t streamOffset = 0;
  std::uint32_t recordIndex = 0;
  StationIdentity identity{};
  BTime time{};
  std::uint16_t sampleCount = 0;
  std::int16_t rateFactor = 0;
  std::int16_t rateMultiplier = 0;
  double sampleRate = 0.0;
  std::uint8_t activityFlags = 0;
  std::uint8_t ioClockFlags = 0;
  std::uint8_t dataQualityFlags = 0;
  std::int32_t timeCorrection = 0;
  std::uint16_t blocketteCount = 0;
  std::uint16_t firstBlocketteOffset = 0;
  std::uint16_t dataOffset = 0;
  std::uint16_t blockette1000Offset = 0;
  Endian endian = Endian::Big;
  std::uint8_t encodingCode = 0;
  std::uint8_t recordLengthExponent = 0;
  std::uint32_t recordLength = 0;
  std::uint32_t payloadLength = 0;
};

struct BlocketteInfo {
  std::uint64_t recordOffset = 0;
  std::uint32_t recordIndex = 0;
  std::uint16_t offset = 0;
  std::uint16_t type = 0;
  std::uint16_t linkField = 0;
  std::uint16_t nextOffset = 0;
  bool linkIsOffset = false;
  bool has1000 = false;
  std::uint8_t encoding = 0;
  std::uint8_t wordOrder = 0;
  std::uint8_t lengthExponent = 0;
  std::uint16_t declaredRecordLength = 0;
  bool has1001 = false;
  std::uint8_t timingQuality = 0;
  std::int8_t microsecondOffset = 0;
  std::uint8_t frameCount = 0;
  bool has100 = false;
  double sampleRate = 0.0;
};

struct WaveSlice {
  std::uint64_t streamOffset = 0;
  std::uint64_t recordOffset = 0;
  std::uint32_t recordIndex = 0;
  std::uint32_t sampleIndexBase = 0;
  std::uint32_t sampleCount = 0;
  bool isDouble = false;
  std::uint8_t encodingCode = 0;
  const std::int32_t* int32Samples = nullptr;
  const double* float64Samples = nullptr;
};

class EventSink {
public:
  virtual ~EventSink() = default;

  virtual void onRecord(const RecordInfo&) noexcept {}
  virtual void onBlockette(const BlocketteInfo&) noexcept {}
  virtual void onWave(const WaveSlice&) noexcept {}
};

class Decoder {
public:
  explicit Decoder(EventSink& sink, Options options = {}) noexcept;
  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;

  Status feed(const std::uint8_t* data, std::size_t size) noexcept;
  Status finish() noexcept;
  void reset() noexcept;

  const Error& error() const noexcept { return error_; }
  bool failed() const noexcept { return failed_; }

  static constexpr std::size_t fixedWorkingBytes() noexcept {
    return sizeof(Decoder);
  }

private:
  enum class PumpResult : std::uint8_t {
    NeedMore = 0,
    Processed = 1,
    Fatal = 2,
  };

  enum class ChainResult : std::uint8_t {
    Ok = 0,
    NeedMore = 1,
    Fatal = 2,
  };

  bool fail(ErrorCode code, std::uint64_t offset, const char* message) noexcept;
  void resetRecordState() noexcept;
  PumpResult pumpOnce() noexcept;
  bool parseFixedHeader() noexcept;
  ChainResult walkChain(bool emit_events) noexcept;
  bool emitAndDecodeRecord() noexcept;
  bool decodeFixedSamples() noexcept;
  bool decodeSteim() noexcept;
  bool unpackSteimWord(std::uint8_t encoding, std::uint8_t controlCode,
                       std::uint32_t word, std::uint64_t wordOffset,
                       std::uint32_t& sampleCount) noexcept;
  void emitInt32Slice(std::uint32_t base, std::uint32_t count,
                      std::uint64_t source_offset, std::uint8_t encoding) noexcept;
  void emitFloat64Slice(std::uint32_t base, std::uint32_t count,
                        std::uint64_t source_offset, std::uint8_t encoding) noexcept;
  int scoreChainTarget(std::uint16_t offset) const noexcept;

  EventSink& sink_;
  Options options_;
  Error error_{};
  bool failed_ = false;

  std::uint64_t total_fed_ = 0;
  std::uint64_t record_start_ = 0;
  std::uint32_t record_index_ = 0;
  std::uint16_t have_ = 0;

  std::uint8_t record_buffer_[kMaxRecordLength]{};

  union SampleBatch {
    std::int32_t int32[256];
    double float64[128];
  } batch_{};

  RecordInfo info_{};
  std::uint32_t decoded_sample_count_ = 0;
  std::uint32_t steim_acc_bits_ = 0;
  std::uint32_t steim_ric_bits_ = 0;
  std::uint64_t steim_ric_offset_ = 0;
};

const char* errorCodeName(ErrorCode code) noexcept;

}  // namespace mseed
