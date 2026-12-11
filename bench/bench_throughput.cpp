// Throughput and resident-memory benchmark for the streaming AMF3 decoder.
//
// The input is generated on the fly as a repeating valid message pattern, so
// the benchmark process never materializes the multi-hundred-megabyte stream.
// Chunk boundaries are placed independently of AMF3 structure (the repeating
// pattern is copied through fixed blocks), exercising cross-shard U29/header
// stitching on every pass.

#include "../tests/amf_encoder.hpp"

#include "amf3/audit.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <sys/resource.h>
#include <vector>

using namespace amf3;
using namespace amf3_test;

namespace {

std::vector<std::uint8_t> build_message_pattern() {
  AmfEncoder e;
  e.object_header(4, true, false);
  e.object_class("media.SignalingEvent");
  e.object_member_name("id");
  e.object_member_name("name");
  e.object_member_name("samples");
  e.object_member_name("blob");
  e.integer_signed(0x1234567);
  e.marker(Marker::String);
  e.string_inline("call-channel-0001");
  e.vector_double_begin(8);
  for (int i = 0; i < 8; ++i) e.be64(static_cast<double>(i) * 0.5);
  std::vector<std::uint8_t> blob(1024);
  for (std::size_t i = 0; i < blob.size(); ++i)
    blob[i] = static_cast<std::uint8_t>((i * 131 + 17) & 0xFF);
  e.byte_array_inline(blob);

  e.string_inline("tags");
  e.array_begin(0);  // sparse pairs only; dense count is a separate trailing field
  e.array_key("codec");
  e.marker(Marker::String);
  e.string_inline("opus");
  e.array_key("bitrate");
  e.integer_signed(48000);
  e.array_end_sparse();

  e.string_inline("peer");
  e.dictionary_begin(1);
  e.marker(Marker::String);
  e.string_inline("region");
  e.marker(Marker::String);
  e.string_inline("cn-east");

  e.object_dynamic_end();
  return e.take();
}

class PatternSource : public IChunkSource {
public:
  PatternSource(std::vector<std::uint8_t> pattern, std::uint64_t total_bytes,
                std::size_t block_size)
      : pattern_(std::move(pattern)),
        total_(total_bytes),
        block_(block_size) {}

  std::span<const std::uint8_t> next_chunk() override {
    if (produced_ >= total_) return {};
    const std::size_t want = static_cast<std::size_t>(
        std::min<std::uint64_t>(block_.size(), total_ - produced_));
    std::size_t filled = 0;
    while (filled < want) {
      const std::size_t take =
          std::min(want - filled, pattern_.size() - pattern_pos_);
      std::memcpy(block_.data() + filled, pattern_.data() + pattern_pos_, take);
      filled += take;
      pattern_pos_ += take;
      if (pattern_pos_ == pattern_.size()) pattern_pos_ = 0;
    }
    produced_ += want;
    return std::span<const std::uint8_t>(block_.data(), want);
  }

private:
  std::vector<std::uint8_t> pattern_;
  std::uint64_t total_;
  std::vector<std::uint8_t> block_;
  std::uint64_t produced_ = 0;
  std::size_t pattern_pos_ = 0;
};

class BenchVisitor : public Visitor {
public:
  std::uint64_t messages = 0;
  std::uint64_t integers = 0;
  std::uint64_t doubles = 0;
  std::uint64_t strings = 0;
  std::uint64_t byte_arrays = 0;
  std::uint64_t byte_bytes = 0;
  std::uint64_t containers = 0;
  Fnv1a64 hash;

  void message_end(std::uint32_t, std::uint64_t) override { ++messages; }
  void value_integer(IntegerEvent, EventMeta) override { ++integers; }
  void value_double(double, EventMeta) override { ++doubles; }
  void value_date(double, EventMeta) override { ++doubles; }
  void value_string(std::string_view text, std::uint32_t, bool,
                    EventMeta) override {
    ++strings;
    hash.update(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
  }
  void byte_array_begin(std::uint64_t length, std::uint32_t, EventMeta) override {
    ++byte_arrays;
    byte_bytes += length;
  }
  void byte_array_chunk(std::span<const std::uint8_t> chunk) override {
    hash.update(chunk);
  }
  void array_begin(ArrayInfo, EventMeta) override { ++containers; }
  void object_begin(ObjectInfo, EventMeta) override { ++containers; }
  void vector_begin(VectorInfo, EventMeta) override { ++containers; }
  void dictionary_begin(DictionaryInfo, EventMeta) override { ++containers; }
  void vector_double_element(double, EventMeta) override { ++doubles; }
};

std::uint64_t max_rss_bytes() {
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) != 0) return 0;
#if defined(__APPLE__)
  return static_cast<std::uint64_t>(usage.ru_maxrss);  // bytes on macOS
#else
  return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024ULL;  // KB -> bytes
#endif
}

double run_pass(const std::vector<std::uint8_t>& pattern, std::uint64_t total,
                std::size_t block_size, BenchVisitor& visitor) {
  PatternSource source(pattern, total, block_size);
  const auto start = std::chrono::steady_clock::now();
  StreamOutcome outcome = decode_source(source, visitor);
  const auto end = std::chrono::steady_clock::now();
  if (!outcome.ok) {
    std::fprintf(stderr, "bench decode error: %s\n",
                 outcome.error ? outcome.error->format().c_str() : "unknown");
    std::exit(1);
  }
  return std::chrono::duration<double>(end - start).count();
}

}  // namespace

int main(int argc, char** argv) {
  std::uint64_t total_bytes = 256ull * 1024 * 1024;
  std::size_t block_size = 65536;
  if (argc >= 2) total_bytes = static_cast<std::uint64_t>(std::strtoull(argv[1], nullptr, 10));
  if (argc >= 3) block_size = static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10));
  if (block_size == 0) block_size = 65536;

  const std::vector<std::uint8_t> pattern = build_message_pattern();

  // Correctness check on one pattern instance via the DOM path.
  DecodeResult check = decode_buffer(pattern);
  if (!check.ok() || check.messages.size() != 1) {
    std::fprintf(stderr, "bench pattern self-check failed\n");
    return 1;
  }
  const ObjectData& root_object = check.messages[0].root.as_object();
  if (root_object.sealed_values.size() != 4) {
    std::fprintf(stderr, "bench pattern shape mismatch\n");
    return 1;
  }

  BenchVisitor visitor;
  // Round the workload down to whole message patterns so the stream ends on a
  // top-level message boundary (the source still splits patterns across blocks).
  const std::uint64_t message_count = total_bytes / pattern.size();
  const std::uint64_t actual_bytes = message_count * pattern.size();
  if (message_count == 0) {
    std::fprintf(stderr, "requested workload smaller than one pattern (%zu)\n",
                 pattern.size());
    return 1;
  }
  const double seconds = run_pass(pattern, actual_bytes, block_size, visitor);
  const double mb_per_second =
      static_cast<double>(actual_bytes) / (1024.0 * 1024.0) / seconds;
  const double decimal_mb_per_second =
      static_cast<double>(actual_bytes) / (1'000'000.0) / seconds;
  const std::uint64_t rss = max_rss_bytes();

  std::printf("amf3_bench: requested=%llu bytes, actual=%llu bytes "
              "(%llu messages), block=%zu pattern=%zu\n",
              static_cast<unsigned long long>(total_bytes),
              static_cast<unsigned long long>(actual_bytes),
              static_cast<unsigned long long>(message_count), block_size,
              pattern.size());
  std::printf("  time=%.3f s  throughput=%.1f MiB/s (%.1f MB/s)\n", seconds,
              mb_per_second, decimal_mb_per_second);
  std::printf("  messages=%llu integers=%llu doubles=%llu strings=%llu "
              "byte_arrays=%llu byte_bytes=%llu containers=%llu\n",
              static_cast<unsigned long long>(visitor.messages),
              static_cast<unsigned long long>(visitor.integers),
              static_cast<unsigned long long>(visitor.doubles),
              static_cast<unsigned long long>(visitor.strings),
              static_cast<unsigned long long>(visitor.byte_arrays),
              static_cast<unsigned long long>(visitor.byte_bytes),
              static_cast<unsigned long long>(visitor.containers));
  std::printf("  payload_fnv1a64=%016llx  max_rss=%llu bytes (%.2f MiB)\n",
              static_cast<unsigned long long>(visitor.hash.value()),
              static_cast<unsigned long long>(rss), rss / (1024.0 * 1024.0));

  // Gate expectations from the task spec (single-core, release build).
  bool gate_ok = decimal_mb_per_second >= 320.0 && (rss == 0 || rss <= 16ull * 1024 * 1024);
  std::printf("  gate(>=320 MB/s, rss<=16MiB): %s\n", gate_ok ? "PASS" : "FAIL");
  return gate_ok ? 0 : 2;
}
