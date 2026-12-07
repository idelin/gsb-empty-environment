// Crash/ASan smoke test: hammer the scanner with random and mutated byte
// streams. The scanner must never crash, hang past the depth caps or leak
// through out-of-bounds accesses on adversarial input.

#include "ljbcscan/ljbc_scan.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::vector<uint8_t> read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in),
                              std::istreambuf_iterator<char>());
}

void exercise(const std::vector<uint8_t>& bytes,
              const ljbcscan::ScanOptions& options) {
  ljbcscan::scan(bytes.data(), bytes.size(), options);
}

} // namespace

int main(int argc, char** argv) {
  std::string corpus_dir = argc > 1 ? argv[1] : "tests/corpus";
  unsigned iterations = argc > 2 ? static_cast<unsigned>(std::stoul(argv[2]))
                                 : 50000;

  std::mt19937 rng(0x4C4A4A00u ^ 0x20261208u);
  std::uniform_int_distribution<unsigned> byte_dist(0, 255);
  // Bias toward bytes that drive ULEB / opcode / flag branches.
  const uint8_t interesting[] = {0x00, 0x01, 0x02, 0x03, 0x08, 0x0F, 0x1B,
                                 0x4A, 0x4C, 0x7F, 0x80, 0xFF, 0xC8, 0x58};

  ljbcscan::ScanOptions tight;
  tight.max_proto_depth = 8;
  tight.max_proto_count = 64;

  // 1) Scan every corpus fixture and a few mutated copies.
  unsigned corpus_files = 0;
  if (fs::exists(corpus_dir)) {
    for (const auto& entry : fs::directory_iterator(corpus_dir)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".bin")
        continue;
      ++corpus_files;
      std::vector<uint8_t> base = read_file(entry.path().string());
      exercise(base, {});
      exercise(base, tight);
      for (unsigned m = 0; m < 64; ++m) {
        std::vector<uint8_t> mutated = base;
        if (!mutated.empty()) {
          unsigned edits = 1 + rng() % 4;
          for (unsigned e = 0; e < edits; ++e) {
            size_t index = rng() % mutated.size();
            mutated[index] =
                (rng() & 1)
                    ? static_cast<uint8_t>(interesting[rng() %
                                                        sizeof(interesting)])
                    : static_cast<uint8_t>(byte_dist(rng));
          }
        }
        exercise(mutated, {});
        exercise(mutated, tight);
      }
    }
  }

  // 2) Fully random streams, sometimes prefixed with the magic header.
  for (unsigned i = 0; i < iterations; ++i) {
    size_t length = rng() % 256;
    std::vector<uint8_t> bytes(length);
    bool magic_prefix = (rng() % 3 == 0);
    if (magic_prefix && length >= 5) {
      bytes[0] = 0x1B;
      bytes[1] = 'L';
      bytes[2] = 'J';
      bytes[3] = static_cast<uint8_t>(rng() % 4); // version 0..3
      bytes[4] = static_cast<uint8_t>(interesting[rng() % 14]);
      for (size_t j = 5; j < length; ++j) {
        bytes[j] = (rng() & 3)
                       ? static_cast<uint8_t>(interesting[rng() % 14])
                       : static_cast<uint8_t>(byte_dist(rng));
      }
    } else {
      for (size_t j = 0; j < length; ++j) {
        bytes[j] = (rng() & 1)
                       ? static_cast<uint8_t>(interesting[rng() % 14])
                       : static_cast<uint8_t>(byte_dist(rng));
      }
    }
    exercise(bytes, {});
    if (i % 7 == 0) exercise(bytes, tight);
  }

  std::printf("ljbc-fuzz: corpus=%u files, random iterations=%u, OK\n",
              corpus_files, iterations);
  return 0;
}
