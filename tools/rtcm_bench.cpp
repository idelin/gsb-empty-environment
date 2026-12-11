#include "rtcm/decoder.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <span>
#include <vector>

namespace {

struct Writer {
  std::vector<std::uint8_t> bytes{1, 0, 0};
  std::uint32_t bit = 24;

  void put(std::uint64_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
      const unsigned shift = count - i - 1U;
      const unsigned target = bit >> 3U;
      if (target >= bytes.size()) {
        bytes.push_back(0);
      }
      if (((value >> shift) & 1U) != 0U) {
        bytes[target] |= static_cast<std::uint8_t>(0x80U >> (bit & 7U));
      }
      ++bit;
    }
  }
};

std::vector<std::uint8_t> make_1006() {
  Writer writer;
  writer.put(1006, 12);
  writer.put(17, 12);
  writer.put(2024, 6);
  writer.put(1, 1);
  writer.put(0, 1);
  writer.put(1, 1);
  writer.put(0, 1);
  writer.put(static_cast<std::uint64_t>(-2130000) & ((1ULL << 38) - 1U), 38);
  writer.put(0, 1);
  writer.put(static_cast<std::uint64_t>(42000000) & ((1ULL << 38) - 1U), 38);
  writer.put(static_cast<std::uint64_t>(1250000) & ((1ULL << 38) - 1U), 38);
  writer.put(15000, 16);

  writer.bytes[0] = rtcm::kPreamble;
  const std::uint16_t length =
      static_cast<std::uint16_t>(writer.bytes.size() - 3U);
  writer.bytes[1] = static_cast<std::uint8_t>(length >> 8U);
  writer.bytes[2] = static_cast<std::uint8_t>(length & 0xFFU);
  const std::uint32_t crc =
      rtcm::crc24q(std::span<const std::uint8_t>(writer.bytes));
  writer.bytes.push_back(static_cast<std::uint8_t>(crc >> 16U));
  writer.bytes.push_back(static_cast<std::uint8_t>(crc >> 8U));
  writer.bytes.push_back(static_cast<std::uint8_t>(crc));
  return writer.bytes;
}

}  // namespace

int main(int argc, char** argv) {
  std::size_t megabyte_target = 512;
  if (argc > 1) {
    megabyte_target = static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10));
  }
  const bool crc_only = argc > 2 && std::strcmp(argv[2], "crc") == 0;
  const std::size_t target_bytes = megabyte_target * 1024U * 1024U;
  const std::vector<std::uint8_t> frame = make_1006();
  std::vector<std::uint8_t> block;
  block.reserve(64U * 1024U);
  while (block.size() + frame.size() <= 64U * 1024U) {
    block.insert(block.end(), frame.begin(), frame.end());
  }

  if (crc_only) {
    const auto start = std::chrono::steady_clock::now();
    std::uint32_t state = 0;
    std::size_t fed = 0;
    while (fed < target_bytes) {
      const std::size_t take = std::min(block.size(), target_bytes - fed);
      state ^= rtcm::crc24q(
          std::span<const std::uint8_t>(block.data(), take));
      fed += take;
    }
    const auto stop = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration<double>(stop - start).count();
    const double megabytes = static_cast<double>(fed) / (1024.0 * 1024.0);
    std::cout << std::fixed << std::setprecision(2)
              << "bytes=" << fed << " crc_state=" << state
              << " seconds=" << seconds
              << " throughput_MB_s=" << megabytes / seconds << '\n';
    return 0;
  }

  std::uint64_t events = 0;
  const auto sink = [&events](const rtcm::Event&) { ++events; };
  rtcm::Decoder decoder(sink);

  const auto start = std::chrono::steady_clock::now();
  std::size_t fed = 0;
  while (fed < target_bytes) {
    const std::size_t take = std::min(block.size(), target_bytes - fed);
    decoder.feed(std::span<const std::uint8_t>(block.data(), take));
    fed += take;
  }
  decoder.finish();
  const auto stop = std::chrono::steady_clock::now();
  const double seconds =
      std::chrono::duration<double>(stop - start).count();
  const double megabytes = static_cast<double>(fed) / (1024.0 * 1024.0);
  const double mbps = megabytes / seconds;

  std::cout << std::fixed << std::setprecision(2)
            << "bytes=" << fed << " events=" << events
            << " seconds=" << seconds << " throughput_MB_s=" << mbps
            << " buffered=" << decoder.buffered_bytes() << '\n';
  return mbps >= 320.0 ? 0 : 1;
}
