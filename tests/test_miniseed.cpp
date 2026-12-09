#include "miniseed/decoder.hpp"
#include "mseed_gen.hpp"

#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using namespace mseed;
using namespace mseed_test;

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                 \
  do {                                                                                  \
    if (!(condition)) {                                                                \
      std::printf("CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #condition);        \
      ++g_failures;                                                                    \
    }                                                                                   \
  } while (0)

struct TraceEvent {
  int kind = 0;  // 0 record, 1 blockette, 2 wave
  RecordInfo record{};
  BlocketteInfo blockette{};
  std::uint64_t offset = 0;
  std::uint32_t record_index = 0;
  std::uint32_t base = 0;
  std::uint32_t count = 0;
  bool is_double = false;
  std::uint8_t encoding = 0;
  std::vector<std::int32_t> int_samples;
  std::vector<double> float_samples;
};

struct TraceSink final : EventSink {
  std::vector<TraceEvent> events;

  void onRecord(const RecordInfo& record) noexcept override {
    TraceEvent event{};
    event.kind = 0;
    event.record = record;
    events.push_back(std::move(event));
  }

  void onBlockette(const BlocketteInfo& blockette) noexcept override {
    TraceEvent event{};
    event.kind = 1;
    event.blockette = blockette;
    event.record_index = blockette.recordIndex;
    events.push_back(std::move(event));
  }

  void onWave(const WaveSlice& wave) noexcept override {
    TraceEvent event{};
    event.kind = 2;
    event.offset = wave.streamOffset;
    event.record_index = wave.recordIndex;
    event.base = wave.sampleIndexBase;
    event.count = wave.sampleCount;
    event.is_double = wave.isDouble;
    event.encoding = wave.encodingCode;
    if (!wave.isDouble && wave.int32Samples != nullptr) {
      event.int_samples.assign(wave.int32Samples, wave.int32Samples + wave.sampleCount);
    } else if (wave.float64Samples != nullptr) {
      event.float_samples.assign(wave.float64Samples, wave.float64Samples + wave.sampleCount);
    }
    events.push_back(std::move(event));
  }
};

struct RunResult {
  TraceSink sink;
  Error error{};
  Status finish_status = Status::Error;
};

RunResult run_stream(const Bytes& data, int mode, std::uint64_t seed) {
  TraceSink sink;
  Decoder decoder(sink);
  Status status = Status::Ok;

  if (mode == 0) {
    status = decoder.feed(data.data(), data.size());
  } else if (mode == 1) {
    for (std::size_t i = 0; i < data.size(); ++i) {
      status = decoder.feed(data.data() + i, 1);
      if (status != Status::Ok) {
        break;
      }
    }
  } else {
    static const std::uint8_t primes[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29,
                                         31, 37, 41, 43, 47, 53, 59, 61, 67,
                                         71, 73, 79, 83, 89, 97};
    std::mt19937_64 rng(seed);
    std::size_t position = 0;
    while (position < data.size() && status == Status::Ok) {
      const std::size_t prime = primes[rng() % (sizeof(primes) / sizeof(primes[0]))];
      const std::size_t chunk = std::min(prime, data.size() - position);
      status = decoder.feed(data.data() + position, chunk);
      position += chunk;
    }
  }

  const Status finish = decoder.finish();
  RunResult result;
  result.sink = std::move(sink);
  result.error = decoder.error();
  result.finish_status = finish;
  return result;
}

bool same_identity(const StationIdentity& a, const StationIdentity& b) {
  return std::memcmp(a.sequence, b.sequence, sizeof(a.sequence)) == 0 &&
         std::memcmp(a.station, b.station, sizeof(a.station)) == 0 &&
         std::memcmp(a.location, b.location, sizeof(a.location)) == 0 &&
         std::memcmp(a.channel, b.channel, sizeof(a.channel)) == 0 &&
         std::memcmp(a.network, b.network, sizeof(a.network)) == 0 &&
         a.quality == b.quality;
}

bool same_record(const RecordInfo& a, const RecordInfo& b) {
  return a.streamOffset == b.streamOffset && a.recordIndex == b.recordIndex &&
         same_identity(a.identity, b.identity) &&
         a.time.year == b.time.year && a.time.dayOfYear == b.time.dayOfYear &&
         a.time.hour == b.time.hour && a.time.minute == b.time.minute &&
         a.time.second == b.time.second && a.time.tenthMilli == b.time.tenthMilli &&
         a.sampleCount == b.sampleCount && a.rateFactor == b.rateFactor &&
         a.rateMultiplier == b.rateMultiplier && a.sampleRate == b.sampleRate &&
         a.activityFlags == b.activityFlags && a.ioClockFlags == b.ioClockFlags &&
         a.dataQualityFlags == b.dataQualityFlags &&
         a.timeCorrection == b.timeCorrection &&
         a.blocketteCount == b.blocketteCount &&
         a.firstBlocketteOffset == b.firstBlocketteOffset &&
         a.dataOffset == b.dataOffset &&
         a.blockette1000Offset == b.blockette1000Offset &&
         a.endian == b.endian && a.encodingCode == b.encodingCode &&
         a.recordLengthExponent == b.recordLengthExponent &&
         a.recordLength == b.recordLength && a.payloadLength == b.payloadLength;
}

bool same_blockette(const BlocketteInfo& a, const BlocketteInfo& b) {
  return a.recordOffset == b.recordOffset && a.recordIndex == b.recordIndex &&
         a.offset == b.offset && a.type == b.type && a.linkField == b.linkField &&
         a.nextOffset == b.nextOffset && a.linkIsOffset == b.linkIsOffset &&
         a.has1000 == b.has1000 && a.encoding == b.encoding &&
         a.wordOrder == b.wordOrder && a.lengthExponent == b.lengthExponent &&
         a.declaredRecordLength == b.declaredRecordLength &&
         a.has1001 == b.has1001 && a.timingQuality == b.timingQuality &&
         a.microsecondOffset == b.microsecondOffset && a.frameCount == b.frameCount &&
         a.has100 == b.has100 && a.sampleRate == b.sampleRate;
}

bool same_trace(const TraceSink& a, const TraceSink& b, const char* label) {
  if (a.events.size() != b.events.size()) {
    std::printf("trace mismatch %s: event counts %zu vs %zu\n", label, a.events.size(),
                b.events.size());
    ++g_failures;
    return false;
  }
  for (std::size_t i = 0; i < a.events.size(); ++i) {
    const TraceEvent& x = a.events[i];
    const TraceEvent& y = b.events[i];
    if (x.kind != y.kind || x.offset != y.offset || x.record_index != y.record_index ||
        x.base != y.base || x.count != y.count || x.is_double != y.is_double ||
        x.encoding != y.encoding || x.int_samples != y.int_samples ||
        x.float_samples != y.float_samples) {
      std::printf("trace mismatch %s at event %zu\n", label, i);
      ++g_failures;
      return false;
    }
    if (x.kind == 0 && !same_record(x.record, y.record)) {
      std::printf("record mismatch %s at event %zu\n", label, i);
      ++g_failures;
      return false;
    }
    if (x.kind == 1 && !same_blockette(x.blockette, y.blockette)) {
      std::printf("blockette mismatch %s at event %zu type %u\n", label, i,
                  x.blockette.type);
      ++g_failures;
      return false;
    }
  }
  return true;
}

void expect_error_equivalent(const Bytes& data, ErrorCode code,
                            std::uint64_t offset, const char* name) {
  const RunResult whole = run_stream(data, 0, 1);
  const RunResult bytewise = run_stream(data, 1, 2);
  const RunResult prime = run_stream(data, 2, 987654321ULL);

  for (const RunResult* result : {&whole, &bytewise, &prime}) {
    CHECK(result->error.code == code);
    if (result->error.code != code) {
      std::printf("  [%s] expected %u got %u at %llu (%s)\n", name,
                  static_cast<unsigned>(code), static_cast<unsigned>(result->error.code),
                  static_cast<unsigned long long>(result->error.offset),
                  errorCodeName(result->error.code));
    }
    CHECK(result->error.offset == offset);
    if (result->error.offset != offset) {
      std::printf("  [%s] expected offset %llu got %llu\n", name,
                  static_cast<unsigned long long>(offset),
                  static_cast<unsigned long long>(result->error.offset));
    }
  }
  same_trace(whole.sink, bytewise.sink, name);
  same_trace(whole.sink, prime.sink, name);
}

const RecordInfo* find_record_event(const TraceSink& sink, std::uint32_t index) {
  for (const TraceEvent& event : sink.events) {
    if (event.kind == 0 && event.record.recordIndex == index) {
      return &event.record;
    }
  }
  return nullptr;
}

const BlocketteInfo* find_blockette(const TraceSink& sink, std::uint32_t record,
                                   std::uint16_t type) {
  for (const TraceEvent& event : sink.events) {
    if (event.kind == 1 && event.blockette.recordIndex == record &&
        event.blockette.type == type) {
      return &event.blockette;
    }
  }
  return nullptr;
}

void check_samples(const TraceSink& sink, std::uint32_t record,
                   const std::vector<std::int32_t>& expected_i,
                   const std::vector<double>& expected_f) {
  std::vector<std::int32_t> got_i;
  std::vector<double> got_f;
  for (const TraceEvent& event : sink.events) {
    if (event.kind != 2 || event.record_index != record) {
      continue;
    }
    if (!event.is_double) {
      got_i.insert(got_i.end(), event.int_samples.begin(), event.int_samples.end());
    } else {
      got_f.insert(got_f.end(), event.float_samples.begin(), event.float_samples.end());
    }
  }
  CHECK(got_i == expected_i);
  CHECK(got_f == expected_f);
}

Bytes make_chain_backward_record() {
  RecordSpec spec;
  spec.length = 4096;
  spec.encoding = 6;
  Bytes out(spec.length, 0);
  fill_fixed_header(out, spec, 48, 256, 2);
  put_u16(out, 48, 1000, false);
  put_u16(out, 50, 128, false);
  out[52] = 6;
  out[53] = 1;
  out[54] = 12;
  out[55] = 0;
  put_u16(out, 128, 1001, false);
  put_u16(out, 130, 48, false);
  out[132] = 99;
  out[133] = 0;
  out[134] = 0;
  out[135] = 1;
  return out;
}

Bytes make_chain_out_of_range_record() {
  RecordSpec spec;
  spec.length = 4096;
  spec.encoding = 6;
  Bytes out(spec.length, 0);
  fill_fixed_header(out, spec, 48, 256, 1);
  put_u16(out, 48, 1000, false);
  put_u16(out, 50, 300, false);
  out[52] = 6;
  out[53] = 1;
  out[54] = 12;
  out[55] = 0;
  return out;
}

Bytes make_missing_1000_record() {
  RecordSpec spec;
  spec.length = 256;
  spec.encoding = 1;
  Bytes out(spec.length, 0);
  fill_fixed_header(out, spec, 48, 56, 1);
  put_u16(out, 48, 1001, false);
  put_u16(out, 50, 8, false);
  out[52] = 99;
  out[53] = 0;
  out[54] = 0;
  out[55] = 1;
  return out;
}

}  // namespace

int main() {
  CHECK(Decoder::fixedWorkingBytes() <= 64U * 1024U);
  std::printf("sizeof(Decoder)=%zu bytes\n", Decoder::fixedWorkingBytes());

  Bytes stream;
  std::vector<std::vector<std::int32_t>> expected_i(9);
  std::vector<std::vector<double>> expected_f(9);

  RecordSpec steim1_be;
  steim1_be.length = 4096;
  steim1_be.little = false;
  steim1_be.encoding = 6;
  steim1_be.network = "IU";
  steim1_be.station = "ANMO";
  steim1_be.channel = "BHZ";
  const SteimRecord steim1 = build_steim_record(steim1_be, 120);
  stream.insert(stream.end(), steim1.bytes.begin(), steim1.bytes.end());
  expected_i[0] = steim1.expected;

  RecordSpec steim2_le;
  steim2_le.length = 4096;
  steim2_le.little = true;
  steim2_le.encoding = 7;
  steim2_le.network = "CH";
  steim2_le.station = "PANIX";
  steim2_le.channel = "LHZ";
  const SteimRecord steim2 = build_steim_record(steim2_le, 160);
  stream.insert(stream.end(), steim2.bytes.begin(), steim2.bytes.end());
  expected_i[1] = steim2.expected;

  RecordSpec steim2_be_short;
  steim2_be_short.length = 512;
  steim2_be_short.little = false;
  steim2_be_short.encoding = 7;
  const SteimRecord steim2_short = build_steim_record(steim2_be_short, 40);
  stream.insert(stream.end(), steim2_short.bytes.begin(), steim2_short.bytes.end());
  expected_i[2] = steim2_short.expected;

  RecordSpec steim1_le_short;
  steim1_le_short.length = 256;
  steim1_le_short.little = true;
  steim1_le_short.encoding = 6;
  const SteimRecord steim1_short = build_steim_record(steim1_le_short, 30);
  stream.insert(stream.end(), steim1_short.bytes.begin(), steim1_short.bytes.end());
  expected_i[3] = steim1_short.expected;

  RecordSpec int16_be;
  int16_be.length = 256;
  int16_be.encoding = 1;
  int16_be.little = false;
  int16_be.addBlockette100 = true;
  int16_be.blockette100Rate = 100.0;
  int16_be.intSamples.resize(90);
  for (std::size_t i = 0; i < int16_be.intSamples.size(); ++i) {
    int16_be.intSamples[i] = static_cast<std::int32_t>((i * 37U) % 2001U) - 1000;
  }
  const Bytes int16_bytes = build_fixed_record(int16_be);
  stream.insert(stream.end(), int16_bytes.begin(), int16_bytes.end());
  expected_i[4] = int16_be.intSamples;

  RecordSpec int32_le;
  int32_le.length = 512;
  int32_le.encoding = 3;
  int32_le.little = true;
  int32_le.intSamples.resize(100);
  for (std::size_t i = 0; i < int32_le.intSamples.size(); ++i) {
    int32_le.intSamples[i] = static_cast<std::int32_t>(i * 100000U - 4'950'000);
  }
  const Bytes int32_bytes = build_fixed_record(int32_le);
  stream.insert(stream.end(), int32_bytes.begin(), int32_bytes.end());
  expected_i[5] = int32_le.intSamples;

  RecordSpec float32_be;
  float32_be.length = 1024;
  float32_be.encoding = 4;
  float32_be.little = false;
  float32_be.floatSamples.resize(200);
  for (std::size_t i = 0; i < float32_be.floatSamples.size(); ++i) {
    const double value = static_cast<double>(static_cast<std::int64_t>(i) - 100) * 0.5;
    float32_be.floatSamples[i] = value;
    expected_f[6].push_back(static_cast<double>(static_cast<float>(value)));
  }
  const Bytes float32_bytes = build_fixed_record(float32_be);
  stream.insert(stream.end(), float32_bytes.begin(), float32_bytes.end());

  RecordSpec float64_le;
  float64_le.length = 256;
  float64_le.encoding = 5;
  float64_le.little = true;
  float64_le.floatSamples.resize(20);
  for (std::size_t i = 0; i < float64_le.floatSamples.size(); ++i) {
    float64_le.floatSamples[i] = static_cast<double>(i) * 1.125 - 10.0;
  }
  const Bytes float64_bytes = build_fixed_record(float64_le);
  stream.insert(stream.end(), float64_bytes.begin(), float64_bytes.end());
  expected_f[7] = float64_le.floatSamples;

  RecordSpec pointer_unknown;
  pointer_unknown.length = 512;
  pointer_unknown.encoding = 1;
  pointer_unknown.little = false;
  pointer_unknown.pointerChain = true;
  pointer_unknown.addBlockette500 = true;
  pointer_unknown.intSamples.resize(200);
  for (std::size_t i = 0; i < pointer_unknown.intSamples.size(); ++i) {
    pointer_unknown.intSamples[i] = static_cast<std::int32_t>((i * 17U) % 501U) - 250;
  }
  const Bytes pointer_bytes = build_fixed_record(pointer_unknown);
  stream.insert(stream.end(), pointer_bytes.begin(), pointer_bytes.end());
  expected_i[8] = pointer_unknown.intSamples;

  const RunResult whole = run_stream(stream, 0, 1);
  const RunResult bytewise = run_stream(stream, 1, 2);
  const RunResult prime = run_stream(stream, 2, 20261209ULL);
  CHECK(whole.error.code == ErrorCode::None);
  CHECK(bytewise.error.code == ErrorCode::None);
  CHECK(prime.error.code == ErrorCode::None);
  if (whole.error.code != ErrorCode::None) {
    std::printf("valid stream error: %u @ %llu %s\n",
                static_cast<unsigned>(whole.error.code),
                static_cast<unsigned long long>(whole.error.offset),
                whole.error.message);
  }
  same_trace(whole.sink, bytewise.sink, "valid-byte");
  same_trace(whole.sink, prime.sink, "valid-prime");

  for (std::uint32_t record = 0; record < 9; ++record) {
    check_samples(whole.sink, record, expected_i[record], expected_f[record]);
  }

  const RecordInfo* record0 = find_record_event(whole.sink, 0);
  CHECK(record0 != nullptr);
  if (record0 != nullptr) {
    CHECK(record0->encodingCode == 6);
    CHECK(record0->recordLength == 4096);
    CHECK(record0->endian == Endian::Big);
    CHECK(record0->identity.station == std::string("ANMO"));
    CHECK(record0->identity.network == std::string("IU"));
    CHECK(record0->sampleCount == steim1.expected.size());
  }
  const BlocketteInfo* b1000_0 = find_blockette(whole.sink, 0, 1000);
  const BlocketteInfo* b1001_0 = find_blockette(whole.sink, 0, 1001);
  CHECK(b1000_0 != nullptr && b1000_0->encoding == 6 && b1000_0->wordOrder == 1 &&
        b1000_0->lengthExponent == 12);
  CHECK(b1001_0 != nullptr && b1001_0->frameCount == 63);

  const RecordInfo* record1 = find_record_event(whole.sink, 1);
  CHECK(record1 != nullptr && record1->endian == Endian::Little &&
        record1->encodingCode == 7);
  const BlocketteInfo* b1000_1 = find_blockette(whole.sink, 1, 1000);
  CHECK(b1000_1 != nullptr && b1000_1->wordOrder == 0);

  const BlocketteInfo* b100_4 = find_blockette(whole.sink, 4, 100);
  CHECK(b100_4 != nullptr && b100_4->has100 && b100_4->sampleRate == 100.0);
  const RecordInfo* record4 = find_record_event(whole.sink, 4);
  CHECK(record4 != nullptr && record4->sampleRate == 100.0);

  const BlocketteInfo* b500_8 = find_blockette(whole.sink, 8, 500);
  const BlocketteInfo* b1000_8 = find_blockette(whole.sink, 8, 1000);
  CHECK(b500_8 != nullptr && b500_8->type == 500);
  CHECK(b1000_8 != nullptr && b1000_8->linkIsOffset && b1000_8->nextOffset == 56);
  CHECK(b500_8 != nullptr && b500_8->linkField == 0);

  for (const TraceEvent& event : whole.sink.events) {
    if (event.kind == 2 && event.record_index == 0) {
      CHECK(event.offset == 64U);
      break;
    }
  }
  for (const TraceEvent& event : whole.sink.events) {
    if (event.kind == 2 && event.record_index == 1) {
      CHECK(event.offset == 4096U + 64U);
      break;
    }
  }

  Bytes bad_quality = steim1.bytes;
  bad_quality[6] = 'X';
  expect_error_equivalent(bad_quality, ErrorCode::BadQualityIndicator, 6, "quality");

  Bytes bad_date = int16_bytes;
  bad_date[24] = 25;
  expect_error_equivalent(bad_date, ErrorCode::BadDateTime, 24, "hour");

  Bytes bad_day = int16_bytes;
  bad_day[22] = 0;
  bad_day[23] = 0;
  expect_error_equivalent(bad_day, ErrorCode::BadDateTime, 22, "day");

  Bytes bad_exponent = steim1.bytes;
  bad_exponent[54] = 13;
  expect_error_equivalent(bad_exponent, ErrorCode::BadRecordLengthExponent, 54, "exponent");

  Bytes unknown_encoding = int16_bytes;
  unknown_encoding[52] = 99;
  expect_error_equivalent(unknown_encoding, ErrorCode::UnknownEncoding, 52, "encoding");

  expect_error_equivalent(make_bad_steim_subcode_record(true), ErrorCode::InvalidSteimCode,
                          72, "steim2-subcode-2-0");
  expect_error_equivalent(make_bad_steim_subcode_record(false), ErrorCode::InvalidSteimCode,
                          72, "steim2-subcode-3-3");
  expect_error_equivalent(make_count_short_record(), ErrorCode::SampleCountMismatch, 30,
                          "sample-count");

  Bytes bad_ric = steim2.bytes;
  bad_ric[steim2.ric_offset] ^= 0xFFU;
  expect_error_equivalent(bad_ric, ErrorCode::SteimCheckMismatch, steim2.ric_offset,
                          "ric");

  expect_error_equivalent(make_chain_backward_record(), ErrorCode::BadBlocketteOffset, 130,
                          "chain-backward");
  expect_error_equivalent(make_chain_out_of_range_record(), ErrorCode::BlocketteOutOfRange,
                          50, "chain-range");
  expect_error_equivalent(make_missing_1000_record(), ErrorCode::MissingBlockette1000, 56,
                          "missing-1000");

  const std::uint32_t truncation_lengths[] = {1, 7, 47, 48, 55, 56, 63, 64,
                                               100, 255, 512, 1000, 4095};
  for (std::uint32_t length : truncation_lengths) {
    Bytes prefix(steim1.bytes.begin(), steim1.bytes.begin() + length);
    expect_error_equivalent(prefix, ErrorCode::TruncatedInput, length, "truncation");
  }

  if (g_failures == 0) {
    std::printf("all miniSEED acceptance checks passed\n");
    return 0;
  }
  std::printf("miniSEED acceptance failures: %d\n", g_failures);
  return 1;
}
