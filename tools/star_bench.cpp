#include "pdbx/star/star_parser.hpp"

#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

using namespace pdbx::star;

namespace {

double elapsed_seconds(
    std::chrono::steady_clock::time_point start,
    std::chrono::steady_clock::time_point finish) noexcept {
  return std::chrono::duration<double>(finish - start).count();
}

class CountingHandler final : public StarEventHandler {
public:
  std::uint64_t data_blocks = 0;
  std::uint64_t key_values = 0;
  std::uint64_t loop_cells = 0;
  std::uint64_t loop_records = 0;
  std::uint64_t diagnostics = 0;

  void on_data_block(const DataBlockEvent&) override { ++data_blocks; }
  void on_key_value(const KeyValueEvent&) override { ++key_values; }
  void on_loop_cell(const LoopCellEvent&) override { ++loop_cells; }
  void on_loop_record(const LoopRecordEvent&) override { ++loop_records; }
  void on_diagnostic(const Diagnostic&) override { ++diagnostics; }
};

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "Usage: star_bench <file> [chunk_bytes]\n";
    return 2;
  }

  const std::string path = argv[1];
  std::size_t chunk_size = 1U * 1024U * 1024U;
  bool event_handler = false;
  for (int i = 2; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--events") {
      event_handler = true;
    } else {
      chunk_size = static_cast<std::size_t>(std::stoull(argument));
      if (chunk_size == 0) {
        std::cerr << "chunk_bytes must be positive\n";
        return 2;
      }
    }
  }

  std::ifstream input(path, std::ios::binary);
  if (!input.good()) {
    std::cerr << "cannot open " << path << '\n';
    return 2;
  }

  std::vector<char> buffer(chunk_size);
  CountingHandler handler;
  Parser parser(event_handler ? &handler : nullptr);
  const auto start = std::chrono::steady_clock::now();

  while (true) {
    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize count = input.gcount();
    if (count > 0) {
      parser.feed(std::string_view(buffer.data(),
                                    static_cast<std::size_t>(count)));
    }
    if (!input) {
      break;
    }
  }

  parser.finish();
  const auto finish = std::chrono::steady_clock::now();
  const double seconds = elapsed_seconds(start, finish);
  const ParseCounters& counters = parser.counters();
  const double bytes = static_cast<double>(counters.input_bytes);

  std::cout << "path=" << path << '\n';
  std::cout << "bytes=" << counters.input_bytes << '\n';
  std::cout << "seconds=" << seconds << '\n';
  std::cout << "throughput_MB_decimal_per_s=" << bytes / seconds / 1'000'000.0
            << '\n';
  std::cout << "throughput_MiB_per_s=" << bytes / seconds / (1024.0 * 1024.0)
            << '\n';
  std::cout << "data_blocks=" << counters.data_blocks << '\n';
  std::cout << "loops=" << counters.loops << '\n';
  std::cout << "loop_records=" << counters.loop_records << '\n';
  std::cout << "loop_cells=" << counters.loop_cells << '\n';
  std::cout << "key_values=" << counters.key_values << '\n';
  std::cout << "diagnostics=" << counters.diagnostics << '\n';
  if (event_handler) {
    std::cout << "handler_data_blocks=" << handler.data_blocks << '\n';
    std::cout << "handler_key_values=" << handler.key_values << '\n';
    std::cout << "handler_loop_cells=" << handler.loop_cells << '\n';
    std::cout << "handler_loop_records=" << handler.loop_records << '\n';
    std::cout << "handler_diagnostics=" << handler.diagnostics << '\n';
  }

#if defined(__APPLE__) || defined(__linux__)
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    std::cout << "ru_maxrss=" << usage.ru_maxrss;
#if defined(__APPLE__)
    std::cout << " unit=bytes estimated_MiB="
              << static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    std::cout << " unit=KiB estimated_MiB="
              << static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
    std::cout << '\n';
  }
#endif

  return counters.diagnostics == 0 ? 0 : 2;
}
