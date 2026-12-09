// ion_dump: streaming Ion 1.0 binary event tracer.
//
// Usage:
//   ion_dump [--chunk N] [--prime SEED] [--hex] <file>
//   ion_dump -            (read binary from stdin)
//
// Feeds the file through ion::IonDecoder using the requested fragmentation
// and prints one deterministic line per event (absolute offsets included).
// Exit code 0 = clean stream, 2 = decode error (error line on stderr).
#include "ion_stream/ion_stream.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::string hex(const std::string& s) {
  static const char* d = "0123456789abcdef";
  std::string out;
  out.reserve(s.size() * 2);
  for (unsigned char c : s) {
    out.push_back(d[c >> 4]);
    out.push_back(d[c & 15]);
  }
  return out;
}

void print_event(const ion::Event& e) {
  std::cout << ion::event_kind_name(e.kind) << " off=" << e.offset;
  if (e.end != 0) std::cout << " end=" << e.end;
  std::cout << " type=" << ion::ion_type_name(e.type);
  if (e.sid != 0 || e.kind == ion::EventKind::FieldName ||
      e.kind == ion::EventKind::Annotation || e.kind == ion::EventKind::SymbolValue ||
      e.kind == ion::EventKind::SymbolDeclared)
    std::cout << " sid=" << e.sid;
  if (e.length != 0) std::cout << " len=" << e.length;
  if (e.kind == ion::EventKind::PayloadSlice) {
    std::cout << " idx=" << e.slice_index << " flags=" << e.flags
              << " data=" << hex(std::string(e.text.data(), e.text.size()));
  } else if (!e.text.empty()) {
    std::cout << " text=" << std::string(e.text.data(), e.text.size());
  }
  if (e.kind == ion::EventKind::BoolValue) std::cout << " value=" << e.u64;
  if (e.kind == ion::EventKind::IntValue || e.kind == ion::EventKind::DecimalValue)
    std::cout << " i64=" << e.i64 << " flags=" << e.flags;
  if (e.kind == ion::EventKind::FloatValue)
    std::cout << " f64=" << e.f64 << " bits=0x" << std::hex << e.u64 << std::dec;
  if (e.kind == ion::EventKind::TimestampValue) {
    std::cout << " prec=" << static_cast<unsigned>(e.precision)
              << " offmin=" << e.offset_minutes
              << " y=" << e.year << " m=" << e.month << " d=" << e.day
              << " H=" << e.hour << " M=" << e.minute << " S=" << e.second
              << " frexp=" << e.frac_exponent;
  }
  if (e.kind == ion::EventKind::VersionMarker) std::cout << " major=" << e.u64;
  if (e.kind == ion::EventKind::SymbolTableReset) std::cout << " reason=" << e.u64;
  if (e.kind == ion::EventKind::SymbolTableUpdate) std::cout << " next_sid=" << e.sid;
  std::cout << '\n';
}

class PrintingSink : public ion::EventSink {
public:
  void on_event(const ion::Event& e) override { print_event(e); }
};

struct XorShift {
  std::uint32_t state;
  explicit XorShift(std::uint32_t seed) : state(seed ? seed : 1u) {}
  std::uint32_t next() {
    std::uint32_t x = state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    state = x;
    return x;
  }
};

std::vector<std::uint8_t> read_file(const std::string& path) {
  if (path == "-") {
    std::vector<std::uint8_t> data;
    char buf[1 << 16];
    while (std::cin) {
      std::cin.read(buf, sizeof(buf));
      std::streamsize n = std::cin.gcount();
      data.insert(data.end(), reinterpret_cast<std::uint8_t*>(buf),
                  reinterpret_cast<std::uint8_t*>(buf) + n);
    }
    return data;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::cerr << "ion_dump: cannot open " << path << "\n";
    std::exit(64);
  }
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

void usage() {
  std::cerr << "usage: ion_dump [--chunk N] [--prime SEED] <file|- >\n";
}

} // namespace

int main(int argc, char** argv) {
  std::string path;
  std::size_t fixed_chunk = 0;
  bool prime = false;
  std::uint32_t prime_seed = 1;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--chunk" && i + 1 < argc) {
      fixed_chunk = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (arg == "--prime" && i + 1 < argc) {
      prime = true;
      prime_seed = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
    } else if (arg == "-h" || arg == "--help") {
      usage();
      return 0;
    } else {
      path = arg;
    }
  }
  if (path.empty()) {
    usage();
    return 64;
  }

  std::vector<std::uint8_t> input = read_file(path);
  PrintingSink sink;
  ion::IonWorkspace ws;
  ion::FixedSymbolTable<8192, 65536> sym;
  ion::IonDecoder dec(sink, ws, sym);

  static const std::size_t primes[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29,
                                        31, 37, 41, 43, 47, 53, 59, 61, 67, 71,
                                        73, 79, 83, 89, 97};
  XorShift rng(prime_seed);
  std::size_t pos = 0;
  while (pos < input.size()) {
    std::size_t chunk = input.size() - pos;
    if (fixed_chunk != 0) chunk = std::min(chunk, fixed_chunk);
    else if (prime) chunk = std::min(chunk, primes[rng.next() % 25]);
    if (!dec.feed(input.data() + pos, chunk)) break;
    pos += chunk;
  }
  if (dec.ok()) dec.finish();
  if (!dec.ok()) {
    const ion::DecodeError& e = dec.error();
    std::cerr << "ERROR " << ion::error_code_name(e.code)
              << " offset=" << e.offset << " message=" << e.message << "\n";
    return 2;
  }
  return 0;
}
