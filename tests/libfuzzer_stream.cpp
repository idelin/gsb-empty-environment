#include "arrow_ipc/stream_parser.hpp"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <span>
#include <vector>

namespace {

int parse_bytes(const std::vector<std::uint8_t>& bytes) {
  if (bytes.empty()) return 0;
  gsb::arrow_ipc::RecordingSink sink;
  gsb::arrow_ipc::StreamParser parser(&sink);
  const auto span = std::span<const std::byte>(
      reinterpret_cast<const std::byte*>(bytes.data()), bytes.size());
  parser.feed(span);
  parser.finish();
  return 0;
}

std::vector<std::uint8_t> read_file(const char* path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    std::cerr << "cannot open " << path << '\n';
    return {};
  }
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input),
                                   std::istreambuf_iterator<char>());
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                       std::size_t size) {
  if (data == nullptr || size == 0) return 0;
  std::vector<std::uint8_t> bytes(data, data + size);
  return parse_bytes(bytes);
}

#ifdef ARROW_IPC_FUZZER_STANDALONE
int main(int argc, char** argv) {
  if (argc > 1) {
    for (int i = 1; i < argc; ++i) {
      const std::vector<std::uint8_t> bytes = read_file(argv[i]);
      if (!bytes.empty()) LLVMFuzzerTestOneInput(bytes.data(), bytes.size());
    }
    return 0;
  }

  std::uint64_t state = 0xabcdef1234567890ULL;
  for (int iteration = 0; iteration < 20000; ++iteration) {
    std::vector<std::uint8_t> bytes(1 + static_cast<std::size_t>(state % 512));
    for (std::uint8_t& value : bytes) {
      state ^= state << 13;
      state ^= state >> 7;
      state ^= state << 17;
      value = static_cast<std::uint8_t>(state & 0xffU);
    }
    LLVMFuzzerTestOneInput(bytes.data(), bytes.size());
  }
  std::cout << "standalone fuzz smoke passed\n";
  return 0;
}
#endif
