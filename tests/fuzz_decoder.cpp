#include "miniseed/decoder.hpp"
#include "mseed_gen.hpp"

#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <random>
#include <vector>

using namespace mseed;
using namespace mseed_test;

namespace {

class NullSink final : public EventSink {
public:
  void onRecord(const RecordInfo&) noexcept override {}
  void onBlockette(const BlocketteInfo&) noexcept override {}
  void onWave(const WaveSlice&) noexcept override {}
};

Error run_once(const Bytes& input, bool chunked, std::mt19937_64& rng) {
  NullSink sink;
  Decoder decoder(sink);
  if (!chunked) {
    decoder.feed(input.data(), input.size());
  } else {
    std::size_t position = 0;
    while (position < input.size()) {
      const std::size_t chunk = 1U + static_cast<std::size_t>(rng() % 64U);
      const std::size_t n = std::min(chunk, input.size() - position);
      if (decoder.feed(input.data() + position, n) != Status::Ok) {
        break;
      }
      position += n;
    }
  }
  decoder.finish();
  return decoder.error();
}

}  // namespace

int main(int argc, char** argv) {
  unsigned long iterations = 20000;
  if (argc == 3 && std::string(argv[1]) == "--iterations") {
    iterations = static_cast<unsigned long>(std::strtoul(argv[2], nullptr, 10));
  }

  RecordSpec steim_spec;
  steim_spec.length = 4096;
  steim_spec.encoding = 7;
  steim_spec.little = false;
  const Bytes valid_steim = build_steim_record(steim_spec, 180).bytes;

  RecordSpec fixed_spec;
  fixed_spec.length = 1024;
  fixed_spec.encoding = 3;
  fixed_spec.little = true;
  fixed_spec.intSamples.resize(180);
  for (std::size_t i = 0; i < fixed_spec.intSamples.size(); ++i) {
    fixed_spec.intSamples[i] = static_cast<std::int32_t>(i * 7919U);
  }
  const Bytes valid_fixed = build_fixed_record(fixed_spec);

  std::mt19937_64 rng(0x5EED1234ULL);
  for (unsigned long iteration = 0; iteration < iterations; ++iteration) {
    Bytes input;
    const unsigned kind = static_cast<unsigned>(rng() % 5U);
    if (kind == 0U) {
      input.resize(static_cast<std::size_t>(rng() % 4200U));
      for (std::uint8_t& byte : input) {
        byte = static_cast<std::uint8_t>(rng() & 0xFFU);
      }
    } else {
      const Bytes& base = (rng() & 1U) ? valid_steim : valid_fixed;
      input = base;
      const unsigned mutations = 1U + static_cast<unsigned>(rng() % 10U);
      for (unsigned m = 0; m < mutations; ++m) {
        const std::size_t position = static_cast<std::size_t>(rng() % input.size());
        switch (rng() % 4U) {
          case 0:
            input[position] = static_cast<std::uint8_t>(rng() & 0xFFU);
            break;
          case 1:
            input[position] = 0;
            break;
          case 2:
            input[position] = 0xFF;
            break;
          default: {
            const std::size_t keep = position + static_cast<std::size_t>(rng() % 64U);
            if (keep < input.size()) {
              input.resize(keep);
            }
            break;
          }
        }
      }
      if (rng() % 7U == 0U) {
        input.resize(static_cast<std::size_t>(rng() % input.size() + 1U));
      }
    }

    const Error whole = run_once(input, false, rng);
    const Error chunked = run_once(input, true, rng);
    if (whole.code != chunked.code || whole.offset != chunked.offset) {
      std::printf("fuzz equivalence failure iteration=%lu size=%zu whole=%u@%llu "
                  "chunked=%u@%llu\n",
                  iteration, input.size(), static_cast<unsigned>(whole.code),
                  static_cast<unsigned long long>(whole.offset),
                  static_cast<unsigned>(chunked.code),
                  static_cast<unsigned long long>(chunked.offset));
      return 1;
    }
  }

  std::printf("fuzz completed: %lu deterministic malformed/random inputs\n", iterations);
  return 0;
}
