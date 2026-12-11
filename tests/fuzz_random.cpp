#include "hessian2/stream.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace hessian2;

namespace {

std::uint64_t random_state = 0x123456789abcdef0ULL;

std::uint32_t next_random() {
  random_state ^= random_state << 13;
  random_state ^= random_state >> 7;
  random_state ^= random_state << 17;
  return static_cast<std::uint32_t>(random_state >> 32);
}

}  // namespace

int main() {
  CallbackSink sink([](const Event&) {});
  const std::uint8_t biased_tags[] = {
      0x00, 0x01, 0x02, 0x1f, 0x20, 0x23, 0x2f, 0x30, 0x33, 0x34, 0x37,
      0x38, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44, 0x46, 0x48, 0x49, 0x4a,
      0x4b, 0x4c, 0x4d, 0x4e, 0x4f, 0x51, 0x52, 0x53, 0x55, 0x56, 0x57,
      0x58, 0x59, 0x5a, 0x5b, 0x5c, 0x5d, 0x5e, 0x5f, 0x60, 0x6f, 0x70,
      0x77, 0x78, 0x7f, 0x80, 0x90, 0xbf, 0xc0, 0xcf, 0xd0, 0xd7, 0xd8,
      0xef, 0xf0, 0xff};

  constexpr int iterations = 30000;
  for (int iteration = 0; iteration < iterations; ++iteration) {
    const std::size_t length = next_random() % 1536;
    std::vector<std::uint8_t> input(length);
    for (std::size_t i = 0; i < length; ++i) {
      input[i] = (next_random() & 1U)
                     ? biased_tags[next_random() % (sizeof(biased_tags) / sizeof(biased_tags[0]))]
                     : static_cast<std::uint8_t>(next_random());
    }

    Options options;
    options.max_depth = 64;
    options.max_class_fields = 256;
    options.max_class_definitions = 64;
    StreamParser parser(sink, options);

    std::size_t offset = 0;
    while (offset < input.size()) {
      const std::size_t chunk = 1 + (next_random() % 37);
      const std::size_t count = std::min(chunk, input.size() - offset);
      const FeedStatus status = parser.feed(
          reinterpret_cast<const std::byte*>(input.data() + offset), count);
      offset += count;
      if (status == FeedStatus::Error) break;
    }
    parser.finish();
  }

  std::printf("random fuzz completed: %d iterations\n", iterations);
  return 0;
}
