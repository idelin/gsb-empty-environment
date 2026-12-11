#include "hessian2/stream.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#else
#include <sys/resource.h>
#endif

using namespace hessian2;

namespace {

class FastWriter {
 public:
  std::vector<std::uint8_t> out;

  void u8(std::uint8_t value) { out.push_back(value); }

  void bytes(const void* data, std::size_t size) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    out.insert(out.end(), p, p + size);
  }

  void text(const char* value) {
    const std::size_t length = std::strlen(value);
    bytes(value, length);
  }

  void be16(std::uint16_t value) {
    u8(static_cast<std::uint8_t>(value >> 8));
    u8(static_cast<std::uint8_t>(value));
  }

  void be32(std::uint32_t value) {
    u8(static_cast<std::uint8_t>(value >> 24));
    u8(static_cast<std::uint8_t>(value >> 16));
    u8(static_cast<std::uint8_t>(value >> 8));
    u8(static_cast<std::uint8_t>(value));
  }

  void int32(std::int32_t value) {
    if (value >= -16 && value <= 47) {
      u8(static_cast<std::uint8_t>(0x90 + value));
    } else if (value >= -2048 && value <= 2047) {
      u8(static_cast<std::uint8_t>(0xC8 + (value >> 8)));
      u8(static_cast<std::uint8_t>(value));
    } else {
      u8('I');
      be32(static_cast<std::uint32_t>(value));
    }
  }

  void string(const char* value) {
    const std::size_t length = std::strlen(value);
    if (length <= 0x1F) {
      u8(static_cast<std::uint8_t>(length));
    } else {
      u8(static_cast<std::uint8_t>(0x30 | ((length >> 8) & 0x03)));
      u8(static_cast<std::uint8_t>(length));
    }
    text(value);
  }

  void chunked_binary(const std::vector<std::uint8_t>& data, std::size_t chunk_size) {
    for (std::size_t offset = 0; offset < data.size(); offset += chunk_size) {
      const std::size_t length = std::min(chunk_size, data.size() - offset);
      u8(offset + length == data.size() ? 'B' : 'A');
      be16(static_cast<std::uint16_t>(length));
      bytes(data.data() + offset, length);
    }
  }

  void chunked_ascii(const std::string& value, std::uint16_t chunk_units) {
    for (std::size_t offset = 0; offset < value.size(); offset += chunk_units) {
      const std::size_t length = std::min<std::size_t>(chunk_units, value.size() - offset);
      u8(offset + length == value.size() ? 'S' : 'R');
      be16(static_cast<std::uint16_t>(length));
      bytes(value.data() + offset, length);
    }
  }
};

class CountingSink final : public EventSink {
 public:
  std::uint64_t events = 0;
  std::uint64_t payload_bytes = 0;
  std::uint64_t checksum = 0;

  void on_event(const Event& event) override {
    ++events;
    payload_bytes += event.data.size();
    for (const std::byte value : event.data) {
      checksum = (checksum * 131U + static_cast<std::uint8_t>(value)) & 0xFFFFFFFFFFFFFFFFULL;
    }
  }
};

std::uint64_t resident_bytes() {
#if defined(__APPLE__)
  task_basic_info_data_t info{};
  mach_msg_type_number_t count = TASK_BASIC_INFO_COUNT;
  const kern_return_t result =
      task_info(mach_task_self(), TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count);
  return result == KERN_SUCCESS ? static_cast<std::uint64_t>(info.resident_size) : 0;
#else
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0) return 0;
  return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024ULL;
#endif
}

std::vector<std::uint8_t> build_block() {
  FastWriter writer;
  writer.u8(0x57);  // Root variable untyped list.

  // A class schema and one instance per root document.
  writer.u8('C');
  writer.string("FeatureRoute");
  writer.int32(4);
  writer.string("id");
  writer.string("name");
  writer.string("score");
  writer.string("blob");
  writer.u8(0x60);  // Compact object class definition 0.
  writer.int32(1);
  writer.string("route-0");
  writer.u8(0x5F); writer.u8(0x00); writer.u8(0x03); writer.u8(0xE8);  // 1000.0
  writer.u8(0x24); writer.u8(1); writer.u8(2); writer.u8(3); writer.u8(4);

  // Dense scalar/record traffic.
  std::uint32_t record = 0;
  while (writer.out.size() < 700ULL * 1024ULL) {
    writer.u8(0x7E);  // Fixed untyped list with 6 fields.
    writer.int32(static_cast<std::int32_t>(record));
    writer.int32(static_cast<std::int32_t>(-static_cast<std::int32_t>(record) - 1));
    writer.u8(0x5F);
    writer.u8(0x00);
    writer.u8(static_cast<std::uint8_t>((record >> 8) & 0xFF));
    writer.u8(static_cast<std::uint8_t>(record & 0xFF));
    writer.string("feature-name");
    writer.u8(0x23); writer.u8(0xAA); writer.u8(0xBB); writer.u8(0xCC);
    writer.u8(0x5B);  // Sixth field: compact double zero.
    ++record;
  }

  // Large chunked binary and text payloads exercise bounded chunk staging.
  std::vector<std::uint8_t> blob(256ULL * 1024ULL);
  for (std::size_t i = 0; i < blob.size(); ++i) blob[i] = static_cast<std::uint8_t>(i * 31U + 7U);
  writer.chunked_binary(blob, 65535);

  std::string text(96ULL * 1024ULL, 'x');
  for (std::size_t i = 0; i < text.size(); i += 17) text[i] = static_cast<char>('A' + (i % 26));
  writer.chunked_ascii(text, 4096);

  writer.u8('Z');  // Close root list.
  return std::move(writer.out);
}

void print_usage() {
  std::fprintf(stderr,
               "usage: hessian_bench [--blocks=N] [--chunk=BYTES] [--help]\n"
               "  --blocks=N   number of complete root blocks (default 1024)\n"
               "  --chunk=N    feed chunk size (default 65536; 0 means whole block)\n");
}

}  // namespace

int main(int argc, char** argv) {
  std::uint64_t blocks = 1024;
  std::size_t chunk_size = 64ULL * 1024ULL;

  for (int i = 1; i < argc; ++i) {
    std::string argument = argv[i];
    if (argument == "--help" || argument == "-h") {
      print_usage();
      return 0;
    }
    if (argument.rfind("--blocks=", 0) == 0) {
      blocks = static_cast<std::uint64_t>(std::strtoull(argument.c_str() + 9, nullptr, 10));
    } else if (argument.rfind("--chunk=", 0) == 0) {
      chunk_size = static_cast<std::size_t>(std::strtoull(argument.c_str() + 8, nullptr, 10));
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", argument.c_str());
      print_usage();
      return 2;
    }
  }

  const std::vector<std::uint8_t> block = build_block();
  CountingSink sink;
  Options options;
  StreamParser parser(sink, options);

  const auto start = std::chrono::steady_clock::now();
  for (std::uint64_t block_index = 0; block_index < blocks; ++block_index) {
    if (chunk_size == 0) {
      const auto status = parser.feed(
          std::span<const std::byte>(reinterpret_cast<const std::byte*>(block.data()),
                                      block.size()));
      if (status == FeedStatus::Error) {
        const Error& error = parser.error();
        std::fprintf(stderr, "parse error: %s @%llu: %s\n",
                     error_code_name(error.code),
                     static_cast<unsigned long long>(error.offset), error.message.c_str());
        return 1;
      }
    } else {
      for (std::size_t offset = 0; offset < block.size(); offset += chunk_size) {
        const std::size_t length = std::min(chunk_size, block.size() - offset);
        const auto status = parser.feed(
            reinterpret_cast<const std::byte*>(block.data() + offset), length);
        if (status == FeedStatus::Error) {
          const Error& error = parser.error();
          std::fprintf(stderr, "parse error at block %llu offset %zu: %s @%llu: %s\n",
                       static_cast<unsigned long long>(block_index), offset,
                       error_code_name(error.code),
                       static_cast<unsigned long long>(error.offset), error.message.c_str());
          return 1;
        }
      }
    }
  }

  if (!parser.finish()) {
    const Error& error = parser.error();
    std::fprintf(stderr, "finish error: %s @%llu: %s\n", error_code_name(error.code),
                 static_cast<unsigned long long>(error.offset), error.message.c_str());
    return 1;
  }
  const auto finish = std::chrono::steady_clock::now();
  const double seconds = std::chrono::duration<double>(finish - start).count();
  const std::uint64_t total_bytes = blocks * block.size();
  const double decimal_mb_per_second = static_cast<double>(total_bytes) / seconds / 1e6;
  const double mib_per_second = static_cast<double>(total_bytes) / seconds / (1024.0 * 1024.0);

  std::printf("block_bytes=%zu blocks=%llu total_bytes=%llu chunk=%zu\n", block.size(),
              static_cast<unsigned long long>(blocks),
              static_cast<unsigned long long>(total_bytes), chunk_size);
  std::printf("elapsed_seconds=%.3f throughput_mb_s=%.1f throughput_mib_s=%.1f\n", seconds,
              decimal_mb_per_second, mib_per_second);
  std::printf("events=%llu payload_bytes=%llu checksum=%016llx\n",
              static_cast<unsigned long long>(sink.events),
              static_cast<unsigned long long>(sink.payload_bytes),
              static_cast<unsigned long long>(sink.checksum));
  std::printf("parser_buffered_bytes=%zu resident_bytes=%llu resident_mib=%.2f\n",
              parser.buffered_bytes(),
              static_cast<unsigned long long>(resident_bytes()),
              static_cast<double>(resident_bytes()) / (1024.0 * 1024.0));
  return 0;
}
