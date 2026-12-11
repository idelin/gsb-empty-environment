#include "warc/warc_file.hpp"

#include <fstream>
#include <stdexcept>

namespace warc {

FinishResult parse_file(const std::string& path, Events events,
                        Options options, std::size_t read_buffer_bytes) {
  if (read_buffer_bytes == 0) read_buffer_bytes = 64U * 1024U;

  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("cannot open WARC file: " + path);
  }

  Parser parser(std::move(events), std::move(options));
  std::vector<std::uint8_t> buffer(read_buffer_bytes);

  while (input) {
    input.read(reinterpret_cast<char*>(buffer.data()),
               static_cast<std::streamsize>(buffer.size()));
    const std::streamsize read_count = input.gcount();
    if (read_count > 0) {
      parser.feed(ByteSpan(buffer.data(),
                           static_cast<std::size_t>(read_count)));
    }
    if (input.bad()) {
      throw std::runtime_error("error while reading WARC file: " + path);
    }
  }

  return parser.finish();
}

}  // namespace warc
