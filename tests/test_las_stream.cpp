#include "las14/las_stream.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace las14;

namespace {

int g_failures = 0;

#define EXPECT_TRUE(condition)                                                 \
  do {                                                                         \
    if (!(condition)) {                                                        \
      ++g_failures;                                                           \
      std::cerr << "EXPECT_TRUE failed: " #condition " at " << __FILE__ << ":" \
                 << __LINE__ << '\n';                                          \
    }                                                                          \
  } while (0)

#define EXPECT_EQ(actual, expected)                                            \
  do {                                                                         \
    auto actual_value = (actual);                                              \
    auto expected_value = (expected);                                          \
    if (!(actual_value == expected_value)) {                                   \
      ++g_failures;                                                           \
      std::cerr << "EXPECT_EQ failed: " #actual " == " #expected " at "        \
                 << __FILE__ << ":" << __LINE__ << '\n';                       \
    }                                                                          \
  } while (0)

void put_u16(std::uint8_t* pointer, std::uint16_t value) {
  pointer[0] = static_cast<std::uint8_t>(value & 0xFFU);
  pointer[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

void put_u32(std::uint8_t* pointer, std::uint32_t value) {
  for (int index = 0; index < 4; ++index) {
    pointer[index] =
        static_cast<std::uint8_t>((value >> (8 * index)) & 0xFFU);
  }
}

void put_u64(std::uint8_t* pointer, std::uint64_t value) {
  for (int index = 0; index < 8; ++index) {
    pointer[index] =
        static_cast<std::uint8_t>((value >> (8 * index)) & 0xFFU);
  }
}

void put_f32(std::uint8_t* pointer, float value) {
  std::uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  put_u32(pointer, bits);
}

void put_f64(std::uint8_t* pointer, double value) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  put_u64(pointer, bits);
}

void put_u16(std::vector<std::uint8_t>& bytes,
              std::size_t offset,
              std::uint16_t value) {
  put_u16(bytes.data() + offset, value);
}

void put_u32(std::vector<std::uint8_t>& bytes,
              std::size_t offset,
              std::uint32_t value) {
  put_u32(bytes.data() + offset, value);
}

void put_u64(std::vector<std::uint8_t>& bytes,
              std::size_t offset,
              std::uint64_t value) {
  put_u64(bytes.data() + offset, value);
}

void copy_fixed_text(std::uint8_t* destination,
                     std::size_t size,
                     const std::string& text) {
  std::memset(destination, 0, size);
  const std::size_t copy_size = std::min(size, text.size());
  std::memcpy(destination, text.data(), copy_size);
}

std::vector<std::uint8_t> pattern_payload(std::size_t size, std::uint8_t seed) {
  std::vector<std::uint8_t> payload(size);
  for (std::size_t index = 0; index < size; ++index) {
    payload[index] = static_cast<std::uint8_t>(
        seed + static_cast<std::uint8_t>(index * 31U) +
        static_cast<std::uint8_t>(index >> 3));
  }
  return payload;
}

std::uint16_t canonical_length(std::uint8_t format) {
  switch (format) {
    case 0: return 20;
    case 1: return 28;
    case 2: return 26;
    case 3: return 34;
    case 4: return 57;
    case 5: return 63;
    case 6: return 30;
    case 7: return 36;
    case 8: return 38;
    case 9: return 59;
    case 10: return 67;
    default: return 0;
  }
}

struct RecordSpec {
  std::string user_id;
  std::uint16_t record_id = 0;
  std::string description;
  std::vector<std::uint8_t> payload;
};

struct BuildConfig {
  std::uint8_t format = 6;
  std::uint64_t point_count = 47;
  std::uint16_t extra_bytes = 0;
  std::vector<RecordSpec> vlrs;
  std::vector<RecordSpec> evlrs;
};

struct BuildResult {
  std::vector<std::uint8_t> bytes;
  std::uint16_t record_length = 0;
  std::uint64_t point_offset = 0;
  std::uint64_t point_end = 0;
  std::vector<std::uint64_t> vlr_offsets;
  std::vector<std::uint64_t> evlr_offsets;
  std::array<std::uint64_t, 15> return_histogram{};
};

std::vector<std::uint8_t> make_point(
    std::uint8_t format,
    std::uint64_t index,
    std::uint16_t record_length,
    std::array<std::uint64_t, 15>& histogram) {
  const std::uint16_t canonical = canonical_length(format);
  std::vector<std::uint8_t> record(record_length, 0);

  const std::int32_t raw_x =
      static_cast<std::int32_t>(-25000 + (index * 97U % 50001U));
  const std::int32_t raw_y =
      static_cast<std::int32_t>(-20000 + (index * 131U % 40001U));
  const std::int32_t raw_z =
      static_cast<std::int32_t>(-500 + (index * 17U % 1000U));
  put_u32(record.data() + 0, static_cast<std::uint32_t>(raw_x));
  put_u32(record.data() + 4, static_cast<std::uint32_t>(raw_y));
  put_u32(record.data() + 8, static_cast<std::uint32_t>(raw_z));
  put_u16(record.data() + 12,
          static_cast<std::uint16_t>(0x1000U + (index * 7U) % 0x1000U));

  const std::uint8_t maximum_returns = format <= 5 ? 5 : 15;
  const std::uint8_t return_number =
      static_cast<std::uint8_t>(index % maximum_returns + 1U);
  const std::uint8_t number_of_returns = maximum_returns;
  histogram[return_number - 1]++;

  if (format <= 5) {
    const std::uint8_t flag_byte = static_cast<std::uint8_t>(
        (return_number & 0x07U) | ((number_of_returns & 0x07U) << 3) |
        ((index & 1U) ? 0x40U : 0U) | ((index & 2U) ? 0x80U : 0U));
    record[14] = flag_byte;
    const std::uint8_t class_byte = static_cast<std::uint8_t>(
        (index % 32U) | ((index & 1U) ? 0x20U : 0U) |
        ((index & 2U) ? 0x40U : 0U) | ((index & 4U) ? 0x80U : 0U));
    record[15] = class_byte;
    record[16] = static_cast<std::uint8_t>(
        static_cast<std::int8_t>((index % 181U) - 90U));
    record[17] = static_cast<std::uint8_t>(index & 0xFFU);
    put_u16(record.data() + 18,
            static_cast<std::uint16_t>(0x1000U + index));

    if (format == 1) {
      put_f64(record.data() + 20, 100000.0 + index * 0.5);
    } else if (format == 2) {
      put_u16(record.data() + 20, static_cast<std::uint16_t>(index + 10));
      put_u16(record.data() + 22, static_cast<std::uint16_t>(index + 20));
      put_u16(record.data() + 24, static_cast<std::uint16_t>(index + 30));
    } else if (format == 3) {
      put_f64(record.data() + 20, 100000.0 + index * 0.5);
      put_u16(record.data() + 28, static_cast<std::uint16_t>(index + 10));
      put_u16(record.data() + 30, static_cast<std::uint16_t>(index + 20));
      put_u16(record.data() + 32, static_cast<std::uint16_t>(index + 30));
    } else if (format == 4) {
      put_f64(record.data() + 20, 100000.0 + index * 0.5);
      record[28] = static_cast<std::uint8_t>(1U + index % 254U);
      put_u64(record.data() + 29, 0x100000ULL + index * 29ULL);
      put_u32(record.data() + 37, static_cast<std::uint32_t>(100U + index % 50U));
      put_f32(record.data() + 41, 1.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 45, 2.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 49, 3.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 53, 4.5F + static_cast<float>(index) * 0.25F);
    } else if (format == 5) {
      put_f64(record.data() + 20, 100000.0 + index * 0.5);
      put_u16(record.data() + 28, static_cast<std::uint16_t>(index + 10));
      put_u16(record.data() + 30, static_cast<std::uint16_t>(index + 20));
      put_u16(record.data() + 32, static_cast<std::uint16_t>(index + 30));
      record[34] = static_cast<std::uint8_t>(1U + index % 254U);
      put_u64(record.data() + 35, 0x100000ULL + index * 29ULL);
      put_u32(record.data() + 43, static_cast<std::uint32_t>(100U + index % 50U));
      put_f32(record.data() + 47, 1.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 51, 2.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 55, 3.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 59, 4.5F + static_cast<float>(index) * 0.25F);
    }
  } else {
    record[14] = static_cast<std::uint8_t>((return_number & 0x0FU) |
                                           ((number_of_returns & 0x0FU) << 4));
    const std::uint8_t flags = static_cast<std::uint8_t>(
        ((index & 1U) ? 0x01U : 0U) | ((index & 2U) ? 0x02U : 0U) |
        ((index & 4U) ? 0x04U : 0U) | ((index & 8U) ? 0x08U : 0U) |
        ((index % 4U) << 4) | ((index & 16U) ? 0x40U : 0U) |
        ((index & 32U) ? 0x80U : 0U));
    record[15] = flags;
    record[16] = static_cast<std::uint8_t>(index % 256U);
    put_u16(record.data() + 17,
            static_cast<std::uint16_t>(
                static_cast<std::int16_t>(-12000 + (index * 137U % 24001U))));
    record[19] = static_cast<std::uint8_t>(index & 0xFFU);
    put_u16(record.data() + 20,
            static_cast<std::uint16_t>(0x1000U + index));
    put_f64(record.data() + 22, 100000.0 + index * 0.5);

    if (format == 7 || format == 8 || format == 10) {
      put_u16(record.data() + 30, static_cast<std::uint16_t>(index + 10));
      put_u16(record.data() + 32, static_cast<std::uint16_t>(index + 20));
      put_u16(record.data() + 34, static_cast<std::uint16_t>(index + 30));
    }
    if (format == 8 || format == 10) {
      put_u16(record.data() + 36,
              static_cast<std::uint16_t>(0x2000U + index));
    }
    if (format == 9) {
      record[30] = static_cast<std::uint8_t>(1U + index % 254U);
      put_u64(record.data() + 31, 0x100000ULL + index * 29ULL);
      put_u32(record.data() + 39, static_cast<std::uint32_t>(100U + index % 50U));
      put_f32(record.data() + 43, 1.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 47, 2.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 51, 3.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 55, 4.5F + static_cast<float>(index) * 0.25F);
    } else if (format == 10) {
      record[38] = static_cast<std::uint8_t>(1U + index % 254U);
      put_u64(record.data() + 39, 0x100000ULL + index * 29ULL);
      put_u32(record.data() + 47, static_cast<std::uint32_t>(100U + index % 50U));
      put_f32(record.data() + 51, 1.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 55, 2.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 59, 3.5F + static_cast<float>(index) * 0.25F);
      put_f32(record.data() + 63, 4.5F + static_cast<float>(index) * 0.25F);
    }
  }

  for (std::uint16_t offset = canonical; offset < record_length; ++offset) {
    record[offset] = static_cast<std::uint8_t>(
        0x80U ^ ((static_cast<unsigned>(index) + offset) * 13U & 0xFFU));
  }
  return record;
}

BuildResult build_las(const BuildConfig& config) {
  BuildResult result;
  result.record_length =
      static_cast<std::uint16_t>(canonical_length(config.format) +
                                  config.extra_bytes);

  std::vector<std::uint8_t> header(kPublicHeaderSize, 0);
  std::memcpy(header.data() + 0, "LASF", 4);
  header[24] = 1;
  header[25] = 4;
  put_u16(header, 4, 1);
  put_u16(header, 6, 0x0001);
  put_u32(header, 8, 0x12345678U);
  copy_fixed_text(header.data() + 26, 32, "las14-stream-test");
  copy_fixed_text(header.data() + 58, 32, "las14-tests");
  put_u16(header, 90, 100);
  put_u16(header, 92, 2026);
  put_u16(header, 94, kPublicHeaderSize);
  put_u32(header, 100, static_cast<std::uint32_t>(config.vlrs.size()));
  header[104] = config.format;
  put_u16(header, 105, result.record_length);
  put_u32(header, 107, static_cast<std::uint32_t>(config.point_count));
  put_f64(header.data() + 131, 0.001);
  put_f64(header.data() + 139, 0.001);
  put_f64(header.data() + 147, 0.001);
  put_f64(header.data() + 155, 500000.0);
  put_f64(header.data() + 163, 400000.0);
  put_f64(header.data() + 171, 100.0);
  put_f64(header.data() + 227, 0.0);
  put_u32(header, 243, static_cast<std::uint32_t>(config.evlrs.size()));
  put_u64(header, 247, config.point_count);

  std::vector<std::uint8_t> point_bytes;
  double min_x = 1.0e300;
  double max_x = -1.0e300;
  double min_y = 1.0e300;
  double max_y = -1.0e300;
  double min_z = 1.0e300;
  double max_z = -1.0e300;
  for (std::uint64_t index = 0; index < config.point_count; ++index) {
    std::vector<std::uint8_t> point = make_point(
        config.format, index, result.record_length, result.return_histogram);
    const std::int32_t raw_x =
        static_cast<std::int32_t>(-25000 + (index * 97U % 50001U));
    const std::int32_t raw_y =
        static_cast<std::int32_t>(-20000 + (index * 131U % 40001U));
    const std::int32_t raw_z =
        static_cast<std::int32_t>(-500 + (index * 17U % 1000U));
    const double x = static_cast<double>(raw_x) * 0.001 + 500000.0;
    const double y = static_cast<double>(raw_y) * 0.001 + 400000.0;
    const double z = static_cast<double>(raw_z) * 0.001 + 100.0;
    min_x = std::min(min_x, x);
    max_x = std::max(max_x, x);
    min_y = std::min(min_y, y);
    max_y = std::max(max_y, y);
    min_z = std::min(min_z, z);
    max_z = std::max(max_z, z);
    point_bytes.insert(point_bytes.end(), point.begin(), point.end());
  }
  put_f64(header.data() + 179, max_x);
  put_f64(header.data() + 187, min_x);
  put_f64(header.data() + 195, max_y);
  put_f64(header.data() + 203, min_y);
  put_f64(header.data() + 211, max_z);
  put_f64(header.data() + 219, min_z);
  for (std::size_t index = 0; index < 15; ++index) {
    put_u64(header.data() + 255 + 8 * index,
            result.return_histogram[index]);
  }
  for (std::size_t index = 0; index < 5; ++index) {
    put_u32(header.data() + 111 + 4 * index,
            static_cast<std::uint32_t>(result.return_histogram[index]));
  }

  std::vector<std::uint8_t> vlr_bytes;
  std::uint64_t cursor = kPublicHeaderSize;
  for (const RecordSpec& spec : config.vlrs) {
    EXPECT_TRUE(spec.payload.size() <= 65535U);
    result.vlr_offsets.push_back(cursor);
    std::vector<std::uint8_t> record(kVlrHeaderSize, 0);
    put_u16(record.data() + 0, 0);
    copy_fixed_text(record.data() + 2, 16, spec.user_id);
    put_u16(record.data() + 18, spec.record_id);
    put_u16(record.data() + 20,
            static_cast<std::uint16_t>(spec.payload.size()));
    copy_fixed_text(record.data() + 22, 32, spec.description);
    vlr_bytes.insert(vlr_bytes.end(), record.begin(), record.end());
    vlr_bytes.insert(vlr_bytes.end(), spec.payload.begin(), spec.payload.end());
    cursor += record.size() + spec.payload.size();
  }

  result.point_offset = kPublicHeaderSize + vlr_bytes.size();
  put_u32(header, 96, static_cast<std::uint32_t>(result.point_offset));
  result.point_end = result.point_offset + point_bytes.size();

  std::vector<std::uint8_t> evlr_bytes;
  cursor = result.point_end;
  for (const RecordSpec& spec : config.evlrs) {
    result.evlr_offsets.push_back(cursor);
    std::vector<std::uint8_t> record(kEvlrHeaderSize, 0);
    put_u16(record.data() + 0, 0);
    copy_fixed_text(record.data() + 2, 16, spec.user_id);
    put_u16(record.data() + 18, spec.record_id);
    put_u64(record.data() + 20, spec.payload.size());
    copy_fixed_text(record.data() + 28, 32, spec.description);
    evlr_bytes.insert(evlr_bytes.end(), record.begin(), record.end());
    evlr_bytes.insert(evlr_bytes.end(), spec.payload.begin(), spec.payload.end());
    cursor += record.size() + spec.payload.size();
  }
  put_u64(header, 235, config.evlrs.empty() ? 0ULL : result.point_end);

  result.bytes.reserve(header.size() + vlr_bytes.size() +
                      point_bytes.size() + evlr_bytes.size());
  result.bytes.insert(result.bytes.end(), header.begin(), header.end());
  result.bytes.insert(result.bytes.end(), vlr_bytes.begin(), vlr_bytes.end());
  result.bytes.insert(result.bytes.end(), point_bytes.begin(), point_bytes.end());
  result.bytes.insert(result.bytes.end(), evlr_bytes.begin(), evlr_bytes.end());
  return result;
}

struct RecordSnapshot {
  RecordInfo info;
  std::vector<std::uint8_t> payload;
  std::vector<std::pair<std::uint64_t, std::size_t>> data_chunks;
};

struct PointSnapshot {
  Point point;
  std::vector<std::uint8_t> raw;
};

struct BatchSnapshot {
  std::uint64_t first_index = 0;
  std::size_t count = 0;
  std::size_t raw_bytes = 0;
  bool operator==(const BatchSnapshot& other) const {
    return first_index == other.first_index && count == other.count &&
           raw_bytes == other.raw_bytes;
  }
};

class Recorder : public EventHandler {
 public:
  std::vector<PublicHeader> headers;
  std::vector<RecordSnapshot> vlrs;
  std::vector<RecordSnapshot> evlrs;
  std::vector<PointSnapshot> points;
  std::vector<BatchSnapshot> batches;
  std::vector<std::string> trace;
  std::uint64_t complete_bytes = 0;
  std::uint64_t complete_points = 0;
  bool complete_called = false;

  void on_header(const PublicHeader& header) override {
    headers.push_back(header);
    trace.push_back("header");
  }

  void on_vlr_start(const RecordInfo& record) override {
    vlrs.emplace_back();
    vlrs.back().info = record;
    trace.push_back("vlr-start:" + std::to_string(record.offset));
  }

  void on_vlr_data(std::uint64_t record_offset,
                   std::uint64_t data_offset,
                   ByteView data) override {
    RecordSnapshot& record = vlrs.back();
    record.payload.insert(record.payload.end(), data.data,
                          data.data + data.size);
    record.data_chunks.emplace_back(data_offset, data.size);
    trace.push_back("vlr-data:" + std::to_string(data_offset) + ":" +
                    std::to_string(data.size));
    (void)record_offset;
  }

  void on_vlr_end(const RecordInfo& record) override {
    trace.push_back("vlr-end:" + std::to_string(record.offset));
  }

  void on_point_chunk(const PointChunk& chunk) override {
    BatchSnapshot batch;
    batch.first_index = chunk.first_index;
    batch.count = chunk.points.size();
    batch.raw_bytes = chunk.raw_records.size();
    batches.push_back(batch);
    trace.push_back("point-batch:" + std::to_string(chunk.first_index) + ":" +
                    std::to_string(chunk.points.size()) + ":" +
                    std::to_string(chunk.raw_records.size()));
    for (const Point& point : chunk.points) {
      PointSnapshot snapshot;
      snapshot.point = point;
      if (!chunk.raw_records.empty()) {
        snapshot.raw.assign(chunk.raw_records.begin() + point.raw_chunk_offset,
                            chunk.raw_records.begin() +
                                point.raw_chunk_offset + point.record_length);
      }
      points.push_back(std::move(snapshot));
    }
  }

  void on_evlr_start(const RecordInfo& record) override {
    evlrs.emplace_back();
    evlrs.back().info = record;
    trace.push_back("evlr-start:" + std::to_string(record.offset));
  }

  void on_evlr_data(std::uint64_t record_offset,
                    std::uint64_t data_offset,
                    ByteView data) override {
    RecordSnapshot& record = evlrs.back();
    record.payload.insert(record.payload.end(), data.data,
                          data.data + data.size);
    record.data_chunks.emplace_back(data_offset, data.size);
    trace.push_back("evlr-data:" + std::to_string(data_offset) + ":" +
                    std::to_string(data.size));
    (void)record_offset;
  }

  void on_evlr_end(const RecordInfo& record) override {
    trace.push_back("evlr-end:" + std::to_string(record.offset));
  }

  void on_complete(std::uint64_t total_bytes,
                   std::uint64_t point_count) override {
    complete_bytes = total_bytes;
    complete_points = point_count;
    complete_called = true;
    trace.push_back("complete:" + std::to_string(total_bytes) + ":" +
                    std::to_string(point_count));
  }
};

struct Outcome {
  bool ok = false;
  ParseError error;
  Recorder recorder;
};

Outcome run_with_steps(const std::vector<std::uint8_t>& bytes,
                       const std::vector<std::size_t>& steps,
                       const Options& options = Options{}) {
  Recorder recorder;
  LasStreamParser parser(recorder, options);
  std::size_t position = 0;
  bool feed_ok = true;
  for (std::size_t step : steps) {
    if (position >= bytes.size()) {
      break;
    }
    const std::size_t length = std::min(step, bytes.size() - position);
    if (!parser.feed(bytes.data() + position, length)) {
      feed_ok = false;
      break;
    }
    position += length;
  }
  const bool finish_ok = parser.finish();
  Outcome outcome;
  outcome.ok = feed_ok && finish_ok && !parser.failed();
  outcome.error = parser.error();
  outcome.recorder = std::move(recorder);
  return outcome;
}

Outcome run_chunked(const std::vector<std::uint8_t>& bytes,
                    std::size_t chunk_size,
                    const Options& options = Options{}) {
  std::vector<std::size_t> steps;
  for (std::size_t position = 0; position < bytes.size();
       position += chunk_size) {
    steps.push_back(std::min(chunk_size, bytes.size() - position));
  }
  if (bytes.empty()) {
    steps.push_back(0);
  }
  return run_with_steps(bytes, steps, options);
}

void expect_point_equal(const Point& actual, const Point& expected) {
#define EXPECT_POINT_FIELD(field) EXPECT_EQ(actual.field, expected.field)
  EXPECT_POINT_FIELD(index);
  EXPECT_POINT_FIELD(offset);
  EXPECT_POINT_FIELD(raw_chunk_offset);
  EXPECT_POINT_FIELD(raw_x);
  EXPECT_POINT_FIELD(raw_y);
  EXPECT_POINT_FIELD(raw_z);
  EXPECT_POINT_FIELD(x);
  EXPECT_POINT_FIELD(y);
  EXPECT_POINT_FIELD(z);
  EXPECT_POINT_FIELD(intensity);
  EXPECT_POINT_FIELD(return_number);
  EXPECT_POINT_FIELD(number_of_returns);
  EXPECT_POINT_FIELD(scan_direction_flag);
  EXPECT_POINT_FIELD(edge_of_flight_line);
  EXPECT_POINT_FIELD(classification);
  EXPECT_POINT_FIELD(classification_flags_raw);
  EXPECT_POINT_FIELD(synthetic);
  EXPECT_POINT_FIELD(key_point);
  EXPECT_POINT_FIELD(withheld);
  EXPECT_POINT_FIELD(overlap);
  EXPECT_POINT_FIELD(scanner_channel);
  EXPECT_POINT_FIELD(scan_angle_raw);
  EXPECT_POINT_FIELD(scan_angle_degrees);
  EXPECT_POINT_FIELD(user_data);
  EXPECT_POINT_FIELD(point_source_id);
  EXPECT_POINT_FIELD(has_gps_time);
  EXPECT_POINT_FIELD(gps_time);
  EXPECT_POINT_FIELD(has_rgb);
  EXPECT_POINT_FIELD(red);
  EXPECT_POINT_FIELD(green);
  EXPECT_POINT_FIELD(blue);
  EXPECT_POINT_FIELD(has_near_infrared);
  EXPECT_POINT_FIELD(near_infrared);
  EXPECT_POINT_FIELD(has_waveform);
  EXPECT_POINT_FIELD(point_format);
  EXPECT_POINT_FIELD(record_length);
  EXPECT_POINT_FIELD(canonical_record_length);
  EXPECT_POINT_FIELD(custom_extra_size);
  if (actual.has_waveform) {
    EXPECT_EQ(actual.waveform.descriptor_index,
              expected.waveform.descriptor_index);
    EXPECT_EQ(actual.waveform.data_offset, expected.waveform.data_offset);
    EXPECT_EQ(actual.waveform.packet_size, expected.waveform.packet_size);
    EXPECT_EQ(actual.waveform.return_location,
              expected.waveform.return_location);
    EXPECT_EQ(actual.waveform.x_t, expected.waveform.x_t);
    EXPECT_EQ(actual.waveform.y_t, expected.waveform.y_t);
    EXPECT_EQ(actual.waveform.z_t, expected.waveform.z_t);
  }
#undef EXPECT_POINT_FIELD
}

void expect_record_equal(const RecordSnapshot& actual,
                         const RecordSnapshot& expected) {
  EXPECT_EQ(actual.info.extended, expected.info.extended);
  EXPECT_EQ(actual.info.offset, expected.info.offset);
  EXPECT_EQ(actual.info.reserved, expected.info.reserved);
  EXPECT_TRUE(actual.info.user_id == expected.info.user_id);
  EXPECT_EQ(actual.info.record_id, expected.info.record_id);
  EXPECT_EQ(actual.info.data_length, expected.info.data_length);
  EXPECT_TRUE(actual.info.description == expected.info.description);
  EXPECT_EQ(actual.info.header_size, expected.info.header_size);
  EXPECT_TRUE(actual.payload == expected.payload);
  EXPECT_TRUE(actual.data_chunks == expected.data_chunks);
}

void expect_recording_equal(const Recorder& actual,
                            const Recorder& expected,
                            const std::string& context) {
  EXPECT_EQ(actual.headers.size(), expected.headers.size());
  if (actual.headers.size() == expected.headers.size() &&
      !actual.headers.empty()) {
    EXPECT_TRUE(actual.headers[0].raw == expected.headers[0].raw);
    EXPECT_EQ(actual.headers[0].point_format,
              expected.headers[0].point_format);
    EXPECT_EQ(actual.headers[0].point_count,
              expected.headers[0].point_count);
  }

  EXPECT_EQ(actual.vlrs.size(), expected.vlrs.size());
  for (std::size_t index = 0;
       index < std::min(actual.vlrs.size(), expected.vlrs.size()); ++index) {
    expect_record_equal(actual.vlrs[index], expected.vlrs[index]);
  }

  EXPECT_EQ(actual.evlrs.size(), expected.evlrs.size());
  for (std::size_t index = 0;
       index < std::min(actual.evlrs.size(), expected.evlrs.size()); ++index) {
    expect_record_equal(actual.evlrs[index], expected.evlrs[index]);
  }

  EXPECT_EQ(actual.points.size(), expected.points.size());
  for (std::size_t index = 0;
       index < std::min(actual.points.size(), expected.points.size()); ++index) {
    expect_point_equal(actual.points[index].point,
                       expected.points[index].point);
    EXPECT_TRUE(actual.points[index].raw == expected.points[index].raw);
  }

  EXPECT_TRUE(actual.batches == expected.batches);
  EXPECT_TRUE(actual.trace == expected.trace);
  EXPECT_EQ(actual.complete_called, expected.complete_called);
  EXPECT_EQ(actual.complete_bytes, expected.complete_bytes);
  EXPECT_EQ(actual.complete_points, expected.complete_points);

  if (g_failures != 0) {
    std::cerr << "recording mismatch in " << context << '\n';
  }
}

void test_all_formats_and_fragmentation() {
  const std::size_t chunk_sizes[] = {
      1, 2, 3, 4, 7, 8, 13, 16, 31, 32, 37, 64, 127, 256, 512, 1024, 4096};
  std::mt19937 random(0x1A514U);

  for (std::uint8_t format = 0; format <= 10; ++format) {
    BuildConfig config;
    config.format = format;
    config.point_count = 47;
    config.extra_bytes = format == 6 ? 13 : (format == 2 ? 9 : (format == 0 ? 3 : 0));
    config.vlrs.push_back({"LAS14_TEST",
                           static_cast<std::uint16_t>(100 + format),
                           "pre-vlr",
                           pattern_payload(123 + format, format + 1)});
    config.vlrs.push_back({"LAS14_BIG",
                           static_cast<std::uint16_t>(101 + format),
                           "large-pre-vlr",
                           pattern_payload(65535, static_cast<std::uint8_t>(7 + format))});
    config.evlrs.push_back({"LAS14_EVLR",
                            static_cast<std::uint16_t>(200 + format),
                            "tail-evlr",
                            pattern_payload(100000, static_cast<std::uint8_t>(11 + format))});

    BuildResult built = build_las(config);
    Outcome baseline = run_chunked(built.bytes, built.bytes.size());
    if (!baseline.ok) {
      std::cerr << "format " << static_cast<unsigned>(format)
                << " baseline failed: offset=" << baseline.error.offset
                << " code=" << error_code_name(baseline.error.code)
                << " message=" << baseline.error.message << '\n';
    }
    EXPECT_TRUE(baseline.ok);
    EXPECT_EQ(baseline.recorder.headers.size(), 1U);
    EXPECT_EQ(baseline.recorder.vlrs.size(), 2U);
    EXPECT_EQ(baseline.recorder.evlrs.size(), 1U);
    EXPECT_EQ(baseline.recorder.points.size(), config.point_count);
    EXPECT_EQ(baseline.recorder.batches.size(), 1U);
    EXPECT_EQ(baseline.recorder.complete_called, true);
    EXPECT_EQ(baseline.recorder.complete_bytes, built.bytes.size());
    if (baseline.recorder.evlrs.size() == 1U) {
      EXPECT_EQ(baseline.recorder.evlrs[0].data_chunks.size(), 2U);
    }

    for (std::size_t chunk_size : chunk_sizes) {
      Outcome fragmented = run_chunked(built.bytes, chunk_size);
      if (!fragmented.ok) {
        std::cerr << "format " << static_cast<unsigned>(format)
                  << " chunk=" << chunk_size << " failed: offset="
                  << fragmented.error.offset
                  << " code=" << error_code_name(fragmented.error.code)
                  << " message=" << fragmented.error.message << '\n';
      }
      EXPECT_TRUE(fragmented.ok);
      expect_recording_equal(fragmented.recorder, baseline.recorder,
                             "format " + std::to_string(format) +
                                 " chunk " + std::to_string(chunk_size));
    }

    for (int trial = 0; trial < 24; ++trial) {
      std::vector<std::size_t> steps;
      std::size_t position = 0;
      while (position < built.bytes.size()) {
        const std::size_t step = 1 + random() % 257;
        steps.push_back(std::min(step, built.bytes.size() - position));
        position += std::min(step, built.bytes.size() - position);
      }
      Outcome randomized = run_with_steps(built.bytes, steps);
      if (!randomized.ok) {
        std::cerr << "format " << static_cast<unsigned>(format)
                  << " random trial " << trial << " failed: offset="
                  << randomized.error.offset
                  << " code=" << error_code_name(randomized.error.code)
                  << " message=" << randomized.error.message << '\n';
      }
      EXPECT_TRUE(randomized.ok);
      expect_recording_equal(randomized.recorder, baseline.recorder,
                            "format " + std::to_string(format) +
                                " random trial " + std::to_string(trial));
    }

    if (format == 6) {
      const Point& first = baseline.recorder.points[0].point;
      EXPECT_EQ(first.offset, built.point_offset);
      EXPECT_EQ(first.record_length, built.record_length);
      EXPECT_EQ(first.canonical_record_length, 30U);
      EXPECT_EQ(first.custom_extra_size, 13U);
      EXPECT_EQ(first.raw_x, -25000);
      EXPECT_TRUE(std::abs(first.x - 499975.0) < 1e-12);
      EXPECT_EQ(first.return_number, 1U);
      EXPECT_EQ(first.number_of_returns, 15U);
      EXPECT_EQ(first.classification, 0U);
      EXPECT_EQ(first.scan_angle_raw, -12000);
      EXPECT_TRUE(std::abs(first.scan_angle_degrees -
                            static_cast<double>(-12000) * 0.006) < 1e-12);
      EXPECT_EQ(first.has_gps_time, true);
      EXPECT_TRUE(std::abs(first.gps_time - 100000.0) < 1e-12);
      EXPECT_TRUE(baseline.recorder.points[0].raw.size() ==
                  built.record_length);
      EXPECT_EQ(baseline.recorder.points[0].raw[30],
                static_cast<std::uint8_t>(
                    0x80U ^ ((0U + 30U) * 13U & 0xFFU)));
    }
  }
}

void expect_error_case(const std::vector<std::uint8_t>& bytes,
                      std::uint64_t expected_offset,
                      ErrorCode expected_code) {
  Outcome one_feed = run_chunked(bytes, bytes.size());
  EXPECT_TRUE(!one_feed.ok);
  EXPECT_EQ(one_feed.error.code, expected_code);
  EXPECT_EQ(one_feed.error.offset, expected_offset);

  Outcome byte_by_byte = run_chunked(bytes, 1);
  EXPECT_TRUE(!byte_by_byte.ok);
  EXPECT_EQ(byte_by_byte.error.code, expected_code);
  EXPECT_EQ(byte_by_byte.error.offset, expected_offset);
}

void test_errors_and_truncation() {
  BuildConfig config;
  config.format = 6;
  config.point_count = 8;
  config.extra_bytes = 4;
  config.vlrs.push_back({"ERR_VLR", 300, "error-vlr",
                         pattern_payload(12, 9)});
  config.evlrs.push_back({"ERR_EVLR", 301, "error-evlr",
                          pattern_payload(20, 10)});
  BuildResult base = build_las(config);

  {
    std::vector<std::uint8_t> mutated = base.bytes;
    mutated[0] = 'X';
    expect_error_case(mutated, 0, ErrorCode::InvalidMagic);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    mutated[2] = 'X';
    expect_error_case(mutated, 2, ErrorCode::InvalidMagic);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    mutated[24] = 2;
    expect_error_case(mutated, 24, ErrorCode::UnsupportedVersion);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    mutated[25] = 3;
    expect_error_case(mutated, 25, ErrorCode::UnsupportedVersion);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    put_u16(mutated, 94, 374);
    expect_error_case(mutated, 94, ErrorCode::InvalidHeader);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    mutated[104] = 11;
    expect_error_case(mutated, 104, ErrorCode::UnsupportedPointFormat);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    mutated[104] = 0x86;
    expect_error_case(mutated, 104, ErrorCode::UnsupportedPointFormat);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    put_u16(mutated, 105, 10);
    expect_error_case(mutated, 105, ErrorCode::LengthOutOfRange);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    put_u32(mutated, 96, 374);
    expect_error_case(mutated, 96, ErrorCode::OffsetConflict);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    put_u32(mutated, 96, static_cast<std::uint32_t>(base.point_offset + 50));
    expect_error_case(mutated, 96, ErrorCode::OffsetConflict);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    put_u16(mutated, base.vlr_offsets[0] + 20, 60000);
    expect_error_case(mutated, base.vlr_offsets[0] + 20,
                      ErrorCode::LengthOutOfRange);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    put_u64(mutated, 235, base.point_end + 10);
    expect_error_case(mutated, base.point_end, ErrorCode::OffsetConflict);
  }
  {
    std::vector<std::uint8_t> mutated = base.bytes;
    put_u64(mutated, 247, config.point_count - 1);
    expect_error_case(mutated, base.point_end - base.record_length,
                      ErrorCode::OffsetConflict);
  }

  for (std::size_t cut = 0; cut < base.bytes.size(); ++cut) {
    std::vector<std::uint8_t> prefix(base.bytes.begin(),
                                     base.bytes.begin() + cut);
    Outcome one_feed = run_chunked(prefix, prefix.size());
    EXPECT_TRUE(!one_feed.ok);
    EXPECT_EQ(one_feed.error.code, ErrorCode::Truncated);
    EXPECT_EQ(one_feed.error.offset, cut);

    Outcome byte_by_byte = run_chunked(prefix, 1);
    EXPECT_TRUE(!byte_by_byte.ok);
    EXPECT_EQ(byte_by_byte.error.code, ErrorCode::Truncated);
    EXPECT_EQ(byte_by_byte.error.offset, cut);
  }
}

void test_zero_count_and_empty_records() {
  BuildConfig config;
  config.format = 0;
  config.point_count = 0;
  config.vlrs.push_back({"EMPTY_VLR", 400, "", {}});
  config.evlrs.push_back({"EMPTY_EVLR", 401, "", {}});
  BuildResult built = build_las(config);
  Outcome outcome = run_chunked(built.bytes, 1);
  if (!outcome.ok) {
    std::cerr << "zero-count failed: " << outcome.error.offset << ' '
              << error_code_name(outcome.error.code) << ' '
              << outcome.error.message << '\n';
  }
  EXPECT_TRUE(outcome.ok);
  EXPECT_EQ(outcome.recorder.points.size(), 0U);
  EXPECT_EQ(outcome.recorder.vlrs.size(), 1U);
  EXPECT_EQ(outcome.recorder.evlrs.size(), 1U);
  EXPECT_EQ(outcome.recorder.complete_called, true);
}

}  // namespace

int main() {
  test_all_formats_and_fragmentation();
  test_errors_and_truncation();
  test_zero_count_and_empty_records();
  if (g_failures == 0) {
    std::cout << "las14 stream tests passed\n";
    return 0;
  }
  std::cerr << g_failures << " test expectation(s) failed\n";
  return 1;
}
