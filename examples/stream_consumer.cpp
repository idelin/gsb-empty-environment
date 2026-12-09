#include "las14/las_stream.hpp"

#include <cstdio>
#include <iostream>
#include <vector>

class Consumer : public las14::EventHandler {
 public:
  void on_header(const las14::PublicHeader& header) override {
    std::cout << "format=" << static_cast<unsigned>(header.point_format)
              << " points=" << header.point_count << '\n';
  }

  void on_point_chunk(const las14::PointChunk& chunk) override {
    for (const las14::Point& point : chunk.points) {
      (void)point;
    }
  }
};

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: stream_consumer <input.las>\n";
    return 1;
  }

  std::FILE* file = std::fopen(argv[1], "rb");
  if (file == nullptr) {
    std::perror("fopen");
    return 1;
  }

  Consumer consumer;
  las14::LasStreamParser parser(consumer);
  std::vector<unsigned char> buffer(1 << 20);

  while (true) {
    const std::size_t count =
        std::fread(buffer.data(), 1, buffer.size(), file);
    if (count == 0) {
      break;
    }
    if (!parser.feed(buffer.data(), count)) {
      const las14::ParseError& error = parser.error();
      std::cerr << "offset=" << error.offset
                << " code=" << las14::error_code_name(error.code)
                << " message=" << error.message << '\n';
      std::fclose(file);
      return 2;
    }
  }

  if (std::fclose(file) != 0) {
    std::perror("fclose");
    return 2;
  }
  if (!parser.finish()) {
    const las14::ParseError& error = parser.error();
    std::cerr << "offset=" << error.offset
              << " code=" << las14::error_code_name(error.code) << '\n';
    return 2;
  }
  std::cout << "consumed=" << parser.points_emitted() << '\n';
  return 0;
}
