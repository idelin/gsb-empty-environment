// Streaming command-line front-end for gsb::unpack::UnpackerCore.
//
// Usage:
//   unpack_cli [--chunk BYTES] [--byte] <file|- >
//
// `-` reads the binary stream from standard input. Events are printed one per
// line in a stable, grep-friendly form. A parse error is reported on stderr
// with the error code and exact absolute offset and the process exits with 2.
// The whole input is never cached: at most --chunk bytes are resident.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "gsb/stream_unpacker.hpp"

namespace {

using gsb::unpack::Event;
using gsb::unpack::EventKind;
using gsb::unpack::ErrorCode;
using gsb::unpack::ParseError;
using gsb::unpack::UnpackerCore;
using gsb::unpack::WireType;

class PrintSink {
public:
  void on_event(const Event& event) {
    std::printf("EVENT %s field=%llu wire=%s value=%llu off=%llu end=%llu\n",
                gsb::unpack::event_kind_name(event.kind),
                static_cast<unsigned long long>(event.field),
                gsb::unpack::wire_type_name(event.wire),
                static_cast<unsigned long long>(event.value),
                static_cast<unsigned long long>(event.offset),
                static_cast<unsigned long long>(event.end));
  }
};

void print_error(const ParseError& error) {
  std::fprintf(stderr,
               "ERROR code=%s offset=%llu detail=%llu message=%s\n",
               gsb::unpack::error_code_name(error.code),
               static_cast<unsigned long long>(error.offset),
               static_cast<unsigned long long>(error.detail),
               error.message != nullptr ? error.message : "");
}

int run_stream(std::istream& input, std::size_t chunk_size) {
  UnpackerCore unpacker;
  PrintSink sink;
  std::vector<char> buffer(chunk_size);

  while (input.good()) {
    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize got = input.gcount();
    if (got <= 0) break;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(buffer.data());
    ParseError error = unpacker.feed(sink, bytes, static_cast<std::size_t>(got));
    if (!error.ok()) {
      print_error(error);
      return 2;
    }
  }

  ParseError error = unpacker.finish(sink);
  if (!error.ok()) {
    print_error(error);
    return 2;
  }
  return 0;
}

void print_usage(const char* program) {
  std::fprintf(stderr,
               "Usage: %s [--chunk BYTES] [--byte] <file|- >\n"
               "  --chunk BYTES  feed chunk size (default 65536)\n"
               "  --byte         feed exactly one byte per read\n"
               "  -              read from stdin\n",
               program);
}

}  // namespace

int main(int argc, char** argv) {
  std::string path;
  std::size_t chunk_size = 64u * 1024u;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      print_usage(argv[0]);
      return 0;
    }
    if (arg == "--byte") {
      chunk_size = 1;
    } else if (arg == "--chunk") {
      if (++i >= argc) {
        std::fprintf(stderr, "error: --chunk requires a value\n");
        print_usage(argv[0]);
        return 64;
      }
      char* end = nullptr;
      const unsigned long long value = std::strtoull(argv[i], &end, 10);
      if (end == argv[i] || value == 0 || value > (1ull << 30)) {
        std::fprintf(stderr, "error: invalid --chunk value: %s\n", argv[i]);
        return 64;
      }
      chunk_size = static_cast<std::size_t>(value);
    } else if (path.empty()) {
      path = arg;
    } else {
      std::fprintf(stderr, "error: unexpected argument: %s\n", arg.c_str());
      print_usage(argv[0]);
      return 64;
    }
  }

  if (path.empty()) {
    print_usage(argv[0]);
    return 64;
  }

  if (path == "-") {
    return run_stream(std::cin, chunk_size);
  }

  std::ifstream file(path, std::ios::binary);
  if (!file) {
    std::fprintf(stderr, "error: cannot open %s\n", path.c_str());
    return 66;
  }
  return run_stream(file, chunk_size);
}
