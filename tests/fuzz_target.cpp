#include "mcap_stream/mcap_stream.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

class FuzzHandler final : public mcap_stream::EventHandler {};

void exercise(const std::vector<std::uint8_t>& input) {
  FuzzHandler handler;
  mcap_stream::Parser parser(handler);
  mcap_stream::Status status = parser.feed(input);
  if (status.ok()) {
    status = parser.finish();
  }

  FuzzHandler byte_handler;
  mcap_stream::Parser byte_parser(byte_handler);
  mcap_stream::Status byte_status = mcap_stream::Status::success();
  for (std::size_t i = 0; i < input.size() && byte_status.ok(); ++i) {
    byte_status = byte_parser.feed(input.data() + i, 1);
  }
  if (byte_status.ok()) {
    byte_status = byte_parser.finish();
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  if (data == nullptr || size > 2U * 1024U * 1024U) {
    return 0;
  }
  const std::vector<std::uint8_t> input(data, data + size);
  exercise(input);
  return 0;
}
