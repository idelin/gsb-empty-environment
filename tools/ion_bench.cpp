// ion_bench: steady-state throughput measurement for ion::IonDecoder.
// Builds a large in-memory Ion stream (large string payloads) and decodes it
// with a non-allocating counting sink.  Usage: ion_bench [--mb 128] [--chunk 0] [--iters 5]
#include "ion_test_support.hpp"

#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace ion_test;

namespace {

class CountSink : public ion::EventSink {
public:
  std::uint64_t events = 0;
  std::uint64_t payload_bytes = 0;
  std::uint64_t slices = 0;
  void on_event(const ion::Event& e) override {
    ++events;
    if (e.kind == ion::EventKind::PayloadSlice) {
      ++slices;
      payload_bytes += e.text.size();
    }
  }
};

std::vector<std::uint8_t> build_stream(std::size_t target_bytes) {
  IonWriter w;
  w.version_marker();
  w.raw(w.write_lst({"bench_field", "bulk"}));
  const std::size_t block = 64 * 1024;
  std::string chunk(block, 'q');
  while (w.out.size() < target_bytes) {
    std::vector<std::uint8_t> value;
    {
      IonWriter s;
      s.write_string(chunk);
      value = s.out;
    }
    IonWriter field;
    field.write_vu(4); // field name "name"
    field.raw(value);
    IonWriter record;
    record.write_container_body(static_cast<std::uint8_t>(ion::IonType::Struct), field.out);
    w.raw(record.out);
  }
  // A large binary payload too.
  std::vector<std::uint8_t> blob(1u << 20, 0x5A);
  w.write_blob(blob);
  return w.out;
}

double run_once(const std::vector<std::uint8_t>& input, std::size_t chunk_size,
                CountSink& sink) {
  ion::IonWorkspace ws;
  ion::FixedSymbolTable<8192, 65536> sym;
  ion::IonDecoder dec(sink, ws, sym);
  auto t0 = std::chrono::steady_clock::now();
  std::size_t pos = 0;
  while (pos < input.size()) {
    std::size_t n = input.size() - pos;
    if (chunk_size) n = std::min(n, chunk_size);
    if (!dec.feed(input.data() + pos, n)) {
      std::cerr << "decode error: " << ion::error_code_name(dec.error().code)
                << " @ " << dec.error().offset << "\n";
      std::exit(3);
    }
    pos += n;
  }
  if (!dec.finish()) {
    std::cerr << "finish error: " << ion::error_code_name(dec.error().code) << "\n";
    std::exit(3);
  }
  auto t1 = std::chrono::steady_clock::now();
  return std::chrono::duration<double>(t1 - t0).count();
}

} // namespace

int main(int argc, char** argv) {
  std::size_t mb = 128;
  std::size_t chunk = 0;
  int iters = 5;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--mb" && i + 1 < argc) mb = static_cast<std::size_t>(std::stoull(argv[++i]));
    else if (a == "--chunk" && i + 1 < argc) chunk = static_cast<std::size_t>(std::stoull(argv[++i]));
    else if (a == "--iters" && i + 1 < argc) iters = std::atoi(argv[++i]);
  }
  const std::vector<std::uint8_t> input = build_stream(mb * 1024ULL * 1024ULL);
  std::cout << "sizeof(IonWorkspace)=" << sizeof(ion::IonWorkspace)
            << " bytes (limit 65536); FixedSymbolTable<8192,65536>="
            << sizeof(ion::FixedSymbolTable<8192, 65536>) << " bytes (bounded LST);"
            << " sizeof(IonDecoder)=" << sizeof(ion::IonDecoder) << " bytes\n";
  std::cout << "stream bytes=" << input.size()
            << " (" << (input.size() / (1024.0 * 1024.0)) << " MiB)"
            << " chunk=" << (chunk ? std::to_string(chunk) : "whole") << "\n";

  double best = 1e9, sum = 0;
  CountSink sink;
  for (int i = 0; i < iters; ++i) {
    CountSink local;
    double secs = run_once(input, chunk, local);
    best = std::min(best, secs);
    sum += secs;
    double mib_s = (input.size() / (1024.0 * 1024.0)) / secs;
    double mb_s = (static_cast<double>(input.size()) / 1e6) / secs;
    std::cout << "iter " << i << ": " << secs * 1000.0 << " ms  "
              << mb_s << " MB/s (decimal)  " << mib_s << " MiB/s"
              << "  events=" << local.events << " slices=" << local.slices
              << " payload=" << local.payload_bytes << "\n";
    sink = local;
  }
  double best_mbs = (static_cast<double>(input.size()) / 1e6) / best;
  double avg_mbs = (static_cast<double>(input.size()) / 1e6) / (sum / iters);
  std::cout << "BEST " << best_mbs << " MB/s ; AVG " << avg_mbs << " MB/s\n";
  return best_mbs >= 300.0 ? 0 : 4;
}
