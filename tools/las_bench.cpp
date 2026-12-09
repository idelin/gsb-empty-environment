#include "las14/las_stream.hpp"

#include <chrono>
#include <cstring>
#include <cstdio>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#endif

using namespace las14;

namespace {

class ChecksumHandler : public EventHandler {
 public:
  std::uint8_t point_format = 0;
  std::uint64_t vlr_count = 0;
  std::uint64_t evlr_count = 0;
  std::uint64_t point_chunks = 0;
  std::uint64_t checksum = 0x123456789ABCDEF0ULL;

  void on_header(const PublicHeader& header) override {
    point_format = header.point_format;
  }

  void on_vlr_start(const RecordInfo&) override { ++vlr_count; }
  void on_evlr_start(const RecordInfo&) override { ++evlr_count; }

  void on_point_chunk(const PointChunk& chunk) override {
    ++point_chunks;
    for (const Point& point : chunk.points) {
      checksum += static_cast<std::uint64_t>(point.raw_x) +
                  static_cast<std::uint64_t>(point.raw_y) +
                  static_cast<std::uint64_t>(point.raw_z);
      checksum ^= point.index * 0x9E3779B97F4A7C15ULL;
      checksum += static_cast<std::uint64_t>(point.intensity) +
                  point.return_number + point.number_of_returns +
                  point.classification + point.scan_angle_raw +
                  point.point_source_id;
      if (point.has_gps_time) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &point.gps_time, sizeof(bits));
        checksum ^= bits;
      }
    }
    for (std::uint8_t byte : chunk.raw_records) {
      checksum = checksum * 131ULL + byte;
    }
  }
};

void print_error(const ParseError& error) {
  std::cerr << "parse error at offset " << error.offset << " ["
            << error_code_name(error.code) << "]: " << error.message
            << '\n';
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: las_bench <file.las> [--chunk BYTES] [--raw]\n";
    return 1;
  }

  const char* path = argv[1];
  std::size_t chunk_size = 1U << 20;
  bool include_raw = false;
  for (int index = 2; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--chunk" && index + 1 < argc) {
      chunk_size = static_cast<std::size_t>(std::stoull(argv[++index]));
    } else if (argument == "--raw") {
      include_raw = true;
    } else {
      std::cerr << "unknown argument: " << argument << '\n';
      return 1;
    }
  }

  std::FILE* file = std::fopen(path, "rb");
  if (file == nullptr) {
    std::perror("fopen");
    return 2;
  }

  std::vector<std::uint8_t> buffer(chunk_size);
  ChecksumHandler handler;
  Options options;
  options.points_per_chunk = 1024;
  options.include_raw_records = include_raw;
  LasStreamParser parser(handler, options);

  const auto start = std::chrono::steady_clock::now();
  std::uint64_t total_bytes = 0;
  bool read_ok = true;
  while (true) {
    const std::size_t read_count =
        std::fread(buffer.data(), 1, buffer.size(), file);
    if (read_count == 0) {
      if (std::ferror(file)) {
        std::perror("fread");
        read_ok = false;
      }
      break;
    }
    total_bytes += read_count;
    if (!parser.feed(buffer.data(), read_count)) {
      print_error(parser.error());
      std::fclose(file);
      return 3;
    }
  }

  if (std::fclose(file) != 0) {
    std::perror("fclose");
    return 2;
  }
  if (!read_ok) {
    return 2;
  }
  if (!parser.finish()) {
    print_error(parser.error());
    return 3;
  }

  const auto finish = std::chrono::steady_clock::now();
  const double seconds =
      std::chrono::duration<double>(finish - start).count();
  const double mib_per_second =
      static_cast<double>(total_bytes) / seconds / (1024.0 * 1024.0);
  const double mb_per_second =
      static_cast<double>(total_bytes) / seconds / 1'000'000.0;

  std::cout << "file=" << path << '\n';
  std::cout << "bytes=" << total_bytes << '\n';
  std::cout << "point_format=" << static_cast<unsigned>(handler.point_format)
            << '\n';
  std::cout << "points=" << parser.points_emitted() << '\n';
  std::cout << "pre_vlrs=" << handler.vlr_count
            << " evlrs=" << handler.evlr_count
            << " point_chunks=" << handler.point_chunks << '\n';
  std::cout << "elapsed_seconds=" << seconds << '\n';
  std::cout << "throughput_mib_s=" << mib_per_second << '\n';
  std::cout << "throughput_mb_s=" << mb_per_second << '\n';
#if defined(__unix__) || defined(__APPLE__)
  struct rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    std::cout << "max_rss_ru_maxrss=" << usage.ru_maxrss << '\n';
  }
#endif
  std::cout << "checksum=" << std::hex << handler.checksum << std::dec
            << '\n';
  return 0;
}
