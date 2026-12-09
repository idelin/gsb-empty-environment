#include "arrow_ipc/stream_parser.hpp"
#include "arrow_fixture_writer.hpp"

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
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
  std::uint64_t batches = 0;
  std::uint64_t dictionaries = 0;
  std::uint64_t ends = 0;

  void on_schema(const SchemaInfo&) override { ++schemas; }
  void on_record_batch(const RecordBatchInfo&) override { ++batches; }
  void on_dictionary_batch(const DictionaryEvent&) override { ++dictionaries; }
  void on_stream_end(const StreamEndInfo&) override { ++ends; }
};

std::vector<std::uint8_t> sequential_i64(std::int64_t rows) {
  std::vector<std::uint8_t> result(static_cast<std::size_t>(rows) * 8);
  for (std::int64_t i = 0; i < rows; ++i) {
    const std::uint64_t value = static_cast<std::uint64_t>(i);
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

StringParts encode_strings(const std::vector<std::string>& values) {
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

struct Config {
  int batches = 128;
  std::int64_t rows = 8192;
  int passes = 64;
  std::size_t chunk_bytes = 1U << 20;
};

}  // namespace

int main(int argc, char** argv) {
  Config config;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    auto value = [&]() -> std::string {
      if (i + 1 >= argc) std::exit(2);
      return argv[++i];
    };
    if (argument == "--batches") config.batches = std::stoi(value());
    else if (argument == "--rows") config.rows = std::stoll(value());
    else if (argument == "--passes") config.passes = std::stoi(value());
    else if (argument == "--chunk")
      config.chunk_bytes = static_cast<std::size_t>(std::stoull(value()));
    else if (argument == "-h" || argument == "--help") {
      std::cout << "usage: arrow_ipc_long_run [--batches N] [--rows N] "
                   "[--passes N] [--chunk BYTES]\n";
      return 0;
    }
  }

  ArrowStreamWriter writer;
  writer.write_schema({{"row_id", ArrowType::Int64, true},
                       {"feature", ArrowType::Utf8, true}});
  for (int batch = 0; batch < config.batches; ++batch) {
    std::vector<std::string> values;
    values.reserve(static_cast<std::size_t>(config.rows));
    for (std::int64_t row = 0; row < config.rows; ++row) {
      values.emplace_back("feature-" + std::to_string(row) + "-value");
    }
    const StringParts strings = encode_strings(values);
    BatchSpec spec;
    spec.row_count = config.rows;
    spec.nodes = {{config.rows, 0}, {config.rows, 0}};
    spec.buffers = {
        {}, sequential_i64(config.rows), {}, strings.offsets, strings.values};
    writer.write_record_batch(spec);
  }
  writer.write_end();

  const std::vector<std::uint8_t>& stream = writer.bytes();
  const std::uint64_t total_bytes =
      static_cast<std::uint64_t>(stream.size()) *
      static_cast<std::uint64_t>(config.passes);
  std::cout << "base stream=" << stream.size() << " bytes, passes="
            << config.passes << ", total=" << total_bytes
            << " bytes (" << total_bytes / (1024ULL * 1024ULL * 1024ULL)
            << " GiB)\n";

  CountingSink sink;
  ParserOptions options;
  options.track_dictionaries = false;
  StreamParser parser(&sink, options);

  const auto start = std::chrono::steady_clock::now();
  for (int pass = 0; pass < config.passes; ++pass) {
    std::size_t offset = 0;
    while (offset < stream.size()) {
      const std::size_t take =
          std::min(config.chunk_bytes, stream.size() - offset);
      const auto chunk = std::span<const std::byte>(
          reinterpret_cast<const std::byte*>(stream.data() + offset), take);
      if (!parser.feed(chunk)) {
        std::cerr << "parse failure pass " << pass << ": "
                  << parser.error().to_string() << '\n';
        return 1;
      }
      offset += take;
    }
    if (!parser.finish()) {
      std::cerr << "finish failure pass " << pass << ": "
                << parser.error().to_string() << '\n';
      return 1;
    }
    if (pass + 1 < config.passes) parser.reset();
  }
  const auto end = std::chrono::steady_clock::now();
  const double seconds =
      std::chrono::duration_cast<std::chrono::duration<double>>(end - start)
          .count();

  struct rusage usage {};
  getrusage(RUSAGE_SELF, &usage);
  std::cout << "parsed=" << total_bytes << " bytes in " << seconds << " s, "
            << static_cast<double>(total_bytes) / seconds / 1'000'000.0
            << " MB/s; events schema=" << sink.schemas
            << " batches=" << sink.batches << " ends=" << sink.ends
            << "; ru_maxrss=" << usage.ru_maxrss << '\n';
  return 0;
}
