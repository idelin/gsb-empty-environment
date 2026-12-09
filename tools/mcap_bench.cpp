#include "mcap_stream/mcap_stream.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

using namespace mcap_stream;

namespace {

class CountingHandler final : public EventHandler {
 public:
  std::size_t headers = 0;
  std::size_t schemas = 0;
  std::size_t channels = 0;
  std::size_t messages = 0;
  std::size_t attachments = 0;
  std::size_t chunk_begins = 0;
  std::size_t chunk_ends = 0;
  std::uint64_t message_payload_bytes = 0;

  void on_header(const HeaderEvent&) override { ++headers; }
  void on_schema(const SchemaEvent&) override { ++schemas; }
  void on_channel(const ChannelEvent&) override { ++channels; }
  void on_message(const MessageEvent& event) override {
    ++messages;
    message_payload_bytes += event.data.size();
  }
  void on_attachment(const AttachmentEvent&) override { ++attachments; }
  void on_chunk_begin(const ChunkEvent&) override { ++chunk_begins; }
  void on_chunk_end(const ChunkEvent&) override { ++chunk_ends; }
};

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: mcap_bench <mcap-file> [read-block-bytes] [--memory]\n";
    return 2;
  }
  const std::string path = argv[1];
  std::size_t block_size = 64U * 1024U;
  bool in_memory = false;
  for (int i = 2; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--memory") {
      in_memory = true;
    } else {
      block_size =
          static_cast<std::size_t>(std::strtoull(argument.c_str(), nullptr, 10));
    }
  }
  block_size = std::max<std::size_t>(1, block_size);

  std::ifstream input(path, std::ios::binary);
  if (!input) {
    std::cerr << "cannot open " << path << '\n';
    return 2;
  }

  std::vector<std::uint8_t> whole_file;
  if (in_memory) {
    input.seekg(0, std::ios::end);
    const std::streamoff file_size = input.tellg();
    input.seekg(0, std::ios::beg);
    if (file_size < 0) {
      std::cerr << "cannot determine file size\n";
      return 2;
    }
    whole_file.resize(static_cast<std::size_t>(file_size));
    input.read(reinterpret_cast<char*>(whole_file.data()), file_size);
    if (!input) {
      std::cerr << "cannot read whole file\n";
      return 2;
    }
  }

  std::vector<std::uint8_t> buffer(block_size);
  CountingHandler handler;
  Parser parser(handler);
  std::uint64_t total_bytes = 0;

  const auto start = std::chrono::steady_clock::now();
  Status parse_status = Status::success();
  if (in_memory) {
    total_bytes = whole_file.size();
    parse_status = parser.feed(whole_file);
  } else {
    while (input) {
      input.read(reinterpret_cast<char*>(buffer.data()),
                 static_cast<std::streamsize>(buffer.size()));
      const std::streamsize read_count = input.gcount();
      if (read_count <= 0) {
        break;
      }
      parse_status =
          parser.feed(buffer.data(), static_cast<std::size_t>(read_count));
      if (!parse_status.ok()) {
        break;
      }
      total_bytes += static_cast<std::uint64_t>(read_count);
    }
  }
  if (parse_status.ok()) {
    parse_status = parser.finish();
  }
  const auto finish = std::chrono::steady_clock::now();
  if (!parse_status.ok()) {
    const ErrorDetail& error = parse_status.error();
    std::cerr << "finish failed: " << error_kind_name(error.kind)
              << " offset=" << error.offset << ' ' << error.message << '\n';
    return 1;
  }

  const double seconds =
      std::chrono::duration<double>(finish - start).count();
  const double decimal_mb_per_second =
      static_cast<double>(total_bytes) / seconds / 1'000'000.0;
  const double mebi_per_second =
      static_cast<double>(total_bytes) / seconds / (1024.0 * 1024.0);
  std::cout << std::fixed << std::setprecision(2)
            << "mode=" << (in_memory ? "memory" : "stream")
            << " bytes=" << total_bytes
            << " seconds=" << seconds
            << " MB/s=" << decimal_mb_per_second
            << " MiB/s=" << mebi_per_second << '\n';
  std::cout << "events headers=" << handler.headers
            << " schemas=" << handler.schemas
            << " channels=" << handler.channels
            << " messages=" << handler.messages
            << " attachments=" << handler.attachments
            << " chunks=" << handler.chunk_ends
            << " message_payload_bytes=" << handler.message_payload_bytes
            << '\n';
  if (decimal_mb_per_second < 250.0) {
    std::cerr << "throughput below 250 MB/s target\n";
    return 3;
  }
  return 0;
}
