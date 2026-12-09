#include "arrow_ipc/stream_parser.hpp"
#include "arrow_fixture_writer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <span>
#include <string>
#include <vector>

using namespace gsb::arrow_ipc;
using namespace gsb::arrow_ipc::test;

namespace {

class CountingSink final : public EventSink {
public:
  std::uint64_t schemas = 0;
  std::uint64_t record_batches = 0;
  std::uint64_t dictionary_batches = 0;
  std::uint64_t ends = 0;
  std::uint64_t buffer_bytes = 0;

  void on_schema(const SchemaInfo&) override { ++schemas; }
  void on_record_batch(const RecordBatchInfo& batch) override {
    ++record_batches;
    for (const BufferView& view : batch.buffer_views) {
      buffer_bytes += view.length;
    }
  }
  void on_dictionary_batch(const DictionaryEvent&) override {
    ++dictionary_batches;
  }
  void on_stream_end(const StreamEndInfo&) override { ++ends; }
};

std::span<const std::byte> byte_span(const std::vector<std::uint8_t>& bytes) {
  return std::span<const std::byte>(
      reinterpret_cast<const std::byte*>(bytes.data()), bytes.size());
}

std::vector<std::uint8_t> sequential_i64(std::int64_t rows) {
  std::vector<std::uint8_t> result(static_cast<std::size_t>(rows) * 8);
  for (std::int64_t i = 0; i < rows; ++i) {
    const std::uint64_t value = static_cast<std::uint64_t>(i) * 0x9e3779b97f4a7c15ULL;
    for (int byte = 0; byte < 8; ++byte) {
      result[static_cast<std::size_t>(i) * 8 + byte] =
          static_cast<std::uint8_t>((value >> (8 * byte)) & 0xffU);
    }
  }
  return result;
}

struct StringParts {
  std::vector<std::uint8_t> offsets;
  std::vector<std::uint8_t> values;
};

StringParts encode_string_columns(const std::vector<std::string>& values) {
  StringParts result;
  std::uint32_t offset = 0;
  auto append_offset = [&](std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      result.offsets.push_back(
          static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU));
    }
  };
  append_offset(0);
  for (const std::string& value : values) {
    result.values.insert(result.values.end(), value.data(),
                         value.data() + value.size());
    offset += static_cast<std::uint32_t>(value.size());
    append_offset(offset);
  }
  return result;
}

StringParts make_string_columns(std::int64_t rows) {
  std::vector<std::string> values;
  values.reserve(static_cast<std::size_t>(rows));
  for (std::int64_t i = 0; i < rows; ++i) {
    values.emplace_back("feature-" + std::to_string(i) + "-value");
  }
  return encode_string_columns(values);
}

struct BenchConfig {
  std::int64_t rows_per_batch = 16384;
  int batch_count = 256;
  std::size_t chunk_bytes = 1U << 20;
  int iterations = 3;
};

BenchConfig parse_args(int argc, char** argv) {
  BenchConfig config;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    auto next_value = [&](const std::string& name) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << "missing value for " << name << '\n';
        std::exit(2);
      }
      return argv[++i];
    };
    if (argument == "--rows") config.rows_per_batch = std::stoll(next_value(argument));
    else if (argument == "--batches") config.batch_count = std::stoi(next_value(argument));
    else if (argument == "--chunk") config.chunk_bytes = static_cast<std::size_t>(std::stoull(next_value(argument)));
    else if (argument == "--iterations") config.iterations = std::stoi(next_value(argument));
    else if (argument == "--help" || argument == "-h") {
      std::cout << "usage: arrow_ipc_bench [--rows N] [--batches N] "
                   "[--chunk BYTES] [--iterations N]\n";
      std::exit(0);
    } else {
      std::cerr << "unknown argument: " << argument << '\n';
      std::exit(2);
    }
  }
  return config;
}

}  // namespace

int main(int argc, char** argv) {
  const BenchConfig config = parse_args(argc, argv);

  ArrowStreamWriter writer;
  writer.write_schema({
      {"row_id", ArrowType::Int64, true},
      {"feature", ArrowType::Utf8, true},
  });

  for (int batch = 0; batch < config.batch_count; ++batch) {
    const StringParts strings = make_string_columns(config.rows_per_batch);
    BatchSpec spec;
    spec.row_count = config.rows_per_batch;
    spec.nodes = {{config.rows_per_batch, 0}, {config.rows_per_batch, 0}};
    spec.buffers = {
        {},
        sequential_i64(config.rows_per_batch),
        {},
        strings.offsets,
        strings.values,
    };
    writer.write_record_batch(spec);
  }
  writer.write_end();

  const std::vector<std::uint8_t>& stream = writer.bytes();
  const double stream_mib = static_cast<double>(stream.size()) / (1024.0 * 1024.0);
  std::cout << std::fixed << std::setprecision(2)
            << "stream=" << stream.size() << " bytes (" << stream_mib
            << " MiB), batches=" << config.batch_count
            << ", rows/batch=" << config.rows_per_batch
            << ", chunk=" << config.chunk_bytes << '\n';

  double best_mbps = 0.0;
  for (int iteration = 0; iteration < config.iterations; ++iteration) {
    CountingSink sink;
    ParserOptions options;
    options.track_dictionaries = false;
    StreamParser parser(&sink, options);

    const auto start = std::chrono::steady_clock::now();
    std::size_t offset = 0;
    while (offset < stream.size()) {
      const std::size_t take = std::min(config.chunk_bytes, stream.size() - offset);
      const auto chunk = byte_span(stream).subspan(offset, take);
      if (!parser.feed(chunk)) {
        std::cerr << "parse failed: " << parser.error().to_string() << '\n';
        return 1;
      }
      offset += take;
    }
    if (!parser.finish()) {
      std::cerr << "finish failed: " << parser.error().to_string() << '\n';
      return 1;
    }
    const auto end = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration_cast<std::chrono::duration<double>>(end - start)
            .count();
    const double mb_per_second =
        static_cast<double>(stream.size()) / seconds / 1'000'000.0;
    const double mib_per_second =
        static_cast<double>(stream.size()) / seconds / (1024.0 * 1024.0);
    best_mbps = std::max(best_mbps, mb_per_second);
    std::cout << "iteration " << iteration + 1 << ": " << std::setprecision(3)
              << seconds << " s, " << std::setprecision(1) << mb_per_second
              << " MB/s (" << mib_per_second << " MiB/s), events schema="
              << sink.schemas << " batches=" << sink.record_batches
              << " ends=" << sink.ends << " buffer_bytes=" << sink.buffer_bytes
              << '\n';
  }

  std::cout << "best throughput: " << std::fixed << std::setprecision(1)
            << best_mbps << " MB/s" << '\n';
  if (best_mbps < 300.0) {
    std::cerr << "throughput target 300 MB/s not met\n";
    return 2;
  }
  return 0;
}
