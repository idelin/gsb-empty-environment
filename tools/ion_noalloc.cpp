// ion_noalloc: proves the decoder hot path performs zero dynamic heap
// allocations.  The tool builds a corpus with the test encoder (test-side
// allocations happen before the counter is reset), then interposes the C++
// allocator and decodes both whole-buffer and single-byte feeds through the
// library with caller-owned workspace and symbol storage.
#include "ion_test_support.hpp"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <new>
#include <vector>

using namespace ion_test;

namespace {
std::atomic<long> g_new_calls{0};

class NullSink : public ion::EventSink {
public:
  void on_event(const ion::Event&) override {}
};

std::vector<std::uint8_t> build_corpus() {
  IonWriter w;
  w.version_marker();
  w.raw(w.write_lst({"zero_alloc_symbol", "another"}));
  for (int i = 0; i < 64; ++i) {
    std::vector<std::uint8_t> value;
    { IonWriter s; s.write_string("hot-path-payload-0123456789"); value = s.out; }
    IonWriter field;
    field.write_vu(4);
    field.raw(value);
    IonWriter rec;
    rec.write_container_body(static_cast<std::uint8_t>(ion::IonType::Struct), field.out);
    w.raw(rec.out);
  }
  std::vector<std::uint8_t> blob(64 * 1024, 0x77);
  w.write_blob(blob);
  return w.out;
}

bool decode_whole(const std::vector<std::uint8_t>& input) {
  NullSink sink;
  ion::IonWorkspace ws;
  ion::FixedSymbolTable<8192, 65536> sym;
  ion::IonDecoder dec(sink, ws, sym);
  g_new_calls.store(0);
  bool ok = dec.feed(input.data(), input.size());
  ok = dec.finish() && ok;
  long allocs = g_new_calls.load();
  std::cout << "whole feed: ok=" << ok << " new calls=" << allocs << "\n";
  return ok && allocs == 0;
}

bool decode_single_bytes(const std::vector<std::uint8_t>& input) {
  NullSink sink;
  ion::IonWorkspace ws;
  ion::FixedSymbolTable<8192, 65536> sym;
  ion::IonDecoder dec(sink, ws, sym);
  g_new_calls.store(0);
  bool ok = true;
  for (std::size_t i = 0; i < input.size(); ++i) {
    if (!dec.feed(input.data() + i, 1)) { ok = false; break; }
  }
  if (ok) ok = dec.finish();
  long allocs = g_new_calls.load();
  std::cout << "single-byte feed: ok=" << ok << " new calls=" << allocs << "\n";
  return ok && allocs == 0;
}
} // namespace

// Allocator interposition for this executable.
void* operator new(std::size_t size) {
  g_new_calls.fetch_add(1, std::memory_order_relaxed);
  if (size == 0) size = 1;
  return std::malloc(size);
}
void* operator new[](std::size_t size) {
  g_new_calls.fetch_add(1, std::memory_order_relaxed);
  if (size == 0) size = 1;
  return std::malloc(size);
}
void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete[](void* ptr) noexcept { std::free(ptr); }

int main() {
  std::vector<std::uint8_t> input = build_corpus();
  std::cout << "corpus bytes=" << input.size() << "\n";
  bool a = decode_whole(input);
  bool b = decode_single_bytes(input);
  std::cout << (a && b ? "ION_NOALLOC_OK\n" : "ION_NOALLOC_FAIL\n");
  return (a && b) ? 0 : 1;
}
