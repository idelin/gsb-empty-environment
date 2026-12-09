#include "miniseed/decoder.hpp"
#include "mseed_gen.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

using namespace mseed;
using namespace mseed_test;

namespace {

std::uint64_t g_new_calls = 0;
std::uint64_t g_new_bytes = 0;
bool g_track_allocations = false;

class CountingSink final : public EventSink {
public:
  std::uint64_t records = 0;
  std::uint64_t blockettes = 0;
  std::uint64_t slices = 0;
  std::uint64_t samples = 0;

  void onRecord(const RecordInfo&) noexcept override { ++records; }
  void onBlockette(const BlocketteInfo&) noexcept override { ++blockettes; }
  void onWave(const WaveSlice& wave) noexcept override {
    ++slices;
    samples += wave.sampleCount;
  }
};

}  // namespace

void* operator new(std::size_t size) {
  if (g_track_allocations) {
    ++g_new_calls;
    g_new_bytes += size;
  }
  void* pointer = std::malloc(size);
  if (pointer == nullptr) {
    throw std::bad_alloc();
  }
  return pointer;
}

void* operator new[](std::size_t size) { return ::operator new(size); }

void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

int main(int argc, char** argv) {
  std::uint64_t cycles = 16384;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--cycles") == 0 && i + 1 < argc) {
      cycles = std::strtoull(argv[++i], nullptr, 10);
    }
  }
  if (cycles == 0) {
    std::printf("cycles must be positive\n");
    return 2;
  }

  RecordSpec steim1_spec;
  steim1_spec.length = 4096;
  steim1_spec.encoding = 6;
  steim1_spec.little = false;
  const SteimRecord steim1 = build_steim_record(steim1_spec, 320);

  RecordSpec steim2_spec;
  steim2_spec.length = 4096;
  steim2_spec.encoding = 7;
  steim2_spec.little = false;
  const SteimRecord steim2 = build_steim_record(steim2_spec, 320);

  CountingSink sink;
  Decoder decoder(sink);

  if (decoder.feed(steim1.bytes.data(), steim1.bytes.size()) != Status::Ok ||
      decoder.feed(steim2.bytes.data(), steim2.bytes.size()) != Status::Ok ||
      decoder.finish() != Status::Ok) {
    std::printf("benchmark setup failed: %s @ %llu\n", decoder.error().message,
                static_cast<unsigned long long>(decoder.error().offset));
    return 1;
  }

  const std::uint64_t total_bytes = cycles * (steim1.bytes.size() + steim2.bytes.size());

  g_new_calls = 0;
  g_new_bytes = 0;
  g_track_allocations = true;
  const auto start = std::chrono::steady_clock::now();
  for (std::uint64_t i = 0; i < cycles; ++i) {
    if (decoder.feed(steim1.bytes.data(), steim1.bytes.size()) != Status::Ok) {
      g_track_allocations = false;
      std::printf("Steim-1 benchmark feed failed: %s @ %llu\n", decoder.error().message,
                  static_cast<unsigned long long>(decoder.error().offset));
      return 1;
    }
    if (decoder.feed(steim2.bytes.data(), steim2.bytes.size()) != Status::Ok) {
      g_track_allocations = false;
      std::printf("Steim-2 benchmark feed failed: %s @ %llu\n", decoder.error().message,
                  static_cast<unsigned long long>(decoder.error().offset));
      return 1;
    }
  }
  const auto stop = std::chrono::steady_clock::now();
  g_track_allocations = false;

  const double seconds = std::chrono::duration<double>(stop - start).count();
  const double megabytes_per_second = static_cast<double>(total_bytes) / seconds / 1.0e6;
  const double mebibytes_per_second =
      static_cast<double>(total_bytes) / seconds / (1024.0 * 1024.0);

  std::printf("decoder_size=%zu bytes\n", Decoder::fixedWorkingBytes());
  std::printf("total_compressed_bytes=%llu\n",
              static_cast<unsigned long long>(total_bytes));
  std::printf("elapsed_seconds=%.6f\n", seconds);
  std::printf("throughput_MB_per_s=%.3f\n", megabytes_per_second);
  std::printf("throughput_MiB_per_s=%.3f\n", mebibytes_per_second);
  std::printf("events records=%llu blockettes=%llu slices=%llu samples=%llu\n",
              static_cast<unsigned long long>(sink.records),
              static_cast<unsigned long long>(sink.blockettes),
              static_cast<unsigned long long>(sink.slices),
              static_cast<unsigned long long>(sink.samples));
  std::printf("steady_state_new_calls=%llu new_bytes=%llu\n",
              static_cast<unsigned long long>(g_new_calls),
              static_cast<unsigned long long>(g_new_bytes));

  if (g_new_calls != 0) {
    std::printf("FAIL: dynamic allocation observed in steady state\n");
    return 1;
  }
  if (megabytes_per_second < 260.0) {
    std::printf("FAIL: throughput below 260 MB/s\n");
    return 1;
  }
  std::printf("benchmark passed\n");
  return 0;
}
