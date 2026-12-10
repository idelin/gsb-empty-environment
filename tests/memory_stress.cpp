// Strict memory-safety and constant-residency stress driver.
//
//  1. Long cyclic valid stream fed with adversarial random chunk sizes through
//     a non-allocating sink; samples RSS to show resident memory does not grow
//     with stream length.
//  2. A very deep (iterative, non-recursive) nesting chain fed one/few bytes
//     at a time.
//  3. A large volume of random/mutated blobs parsed under random splits; under
//     ASan/UBSan this exercises all bounds checks and state restoration.
//
// Usage: memory_stress [--bytes N] [--depth D] [--fuzz-count N]

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "gsb/stream_unpacker.hpp"
#include "rss_sample.hpp"

using namespace gsb::unpack;

namespace {

struct XorShift64 {
  std::uint64_t state;
  explicit XorShift64(std::uint64_t seed) : state(seed) {}
  std::uint64_t next() {
    std::uint64_t x = state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    state = x;
    return x;
  }
  unsigned below(unsigned bound) { return static_cast<unsigned>(next() % bound); }
};

struct CountingSink {
  std::uint64_t fields = 0;
  std::uint64_t begins = 0;
  std::uint64_t ends = 0;

  void on_event(const Event& event) {
    switch (event.kind) {
      case EventKind::Field: ++fields; break;
      case EventKind::BeginRecord: ++begins; break;
      case EventKind::EndRecord: ++ends; break;
      default: break;
    }
  }
};

void append_varint(std::vector<std::uint8_t>& out, std::uint64_t value) {
  do {
    std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7Fu);
    value >>= 7;
    if (value != 0) byte |= 0x80u;
    out.push_back(byte);
  } while (value != 0);
}

std::vector<std::uint8_t> build_frame_template(std::size_t target) {
  std::vector<std::uint8_t> templ;
  templ.reserve(target + 256);
  std::uint64_t id = 1;
  while (templ.size() < target) {
    std::vector<std::uint8_t> record;
    record.push_back(0x08);  // field 1, varint
    append_varint(record, id);

    std::vector<std::uint8_t> nested;
    nested.push_back(0x08);  // nested field 1
    append_varint(nested, id & 0xFFFFu);
    nested.push_back(0x10);  // nested field 2
    append_varint(nested, id * 3u);

    record.push_back(0x12);  // record field 2, length-delimited
    append_varint(record, nested.size());
    record.insert(record.end(), nested.begin(), nested.end());

    templ.push_back(0x0A);  // top-level field 1 length-delimited
    append_varint(templ, record.size());
    templ.insert(templ.end(), record.begin(), record.end());
    ++id;
  }
  return templ;
}

int run_long_stream(std::uint64_t total_bytes) {
  const std::vector<std::uint8_t> templ = build_frame_template(1u << 20);
  const std::uint64_t repetitions =
      std::max<std::uint64_t>(1, total_bytes / templ.size());
  const std::uint64_t planned = repetitions * templ.size();

  UnpackerCore unpacker;
  CountingSink sink;
  XorShift64 rng(0xBEEFCAFE);

  std::vector<std::uint64_t> rss_samples;
  rss_samples.push_back(gsb::test_util::current_rss_bytes());
  std::uint64_t processed = 0;
  std::uint64_t next_sample = 32ULL * 1024ULL * 1024ULL;

  for (std::uint64_t rep = 0; rep < repetitions; ++rep) {
    std::size_t offset = 0;
    while (offset < templ.size()) {
      unsigned chunk = 1u + rng.below(4096);
      chunk = static_cast<unsigned>(std::min<std::size_t>(chunk, templ.size() - offset));
      ParseError error = unpacker.feed(sink, templ.data() + offset, chunk);
      if (!error.ok()) {
        std::fprintf(stderr, "long stream error code=%s offset=%llu\n",
                     error_code_name(error.code),
                     static_cast<unsigned long long>(error.offset));
        return 1;
      }
      offset += chunk;
      processed += chunk;
      if (processed >= next_sample) {
        rss_samples.push_back(gsb::test_util::current_rss_bytes());
        next_sample += 32ULL * 1024ULL * 1024ULL;
      }
    }
  }
  ParseError finish = unpacker.finish(sink);
  if (!finish.ok()) {
    std::fprintf(stderr, "long stream finish error code=%s offset=%llu\n",
                 error_code_name(finish.code),
                 static_cast<unsigned long long>(finish.offset));
    return 1;
  }

  std::uint64_t rss_min = UINT64_MAX;
  std::uint64_t rss_max = 0;
  for (std::uint64_t sample : rss_samples) {
    if (sample != 0) {
      rss_min = std::min(rss_min, sample);
      rss_max = std::max(rss_max, sample);
    }
  }
  std::printf("LONG ok bytes=%llu events(f/b/e)=%llu/%llu/%llu rss_samples=%zu "
              "rss_min=%llu rss_max=%llu\n",
              static_cast<unsigned long long>(planned),
              static_cast<unsigned long long>(sink.fields),
              static_cast<unsigned long long>(sink.begins),
              static_cast<unsigned long long>(sink.ends), rss_samples.size(),
              static_cast<unsigned long long>(rss_min == UINT64_MAX ? 0 : rss_min),
              static_cast<unsigned long long>(rss_max));

  if (!gsb::test_util::under_sanitizer() && rss_min != UINT64_MAX) {
    const std::uint64_t growth = rss_max > rss_min ? rss_max - rss_min : 0;
    if (growth > 128ULL * 1024ULL * 1024ULL) {
      std::fprintf(stderr, "RSS growth %llu bytes exceeds 128 MiB floor\n",
                   static_cast<unsigned long long>(growth));
      return 1;
    }
  }
  return 0;
}

int run_deep_chain(unsigned depth) {
  std::vector<std::uint8_t> chain = {0x08, 0x2A};
  for (unsigned level = 0; level < depth; ++level) {
    std::vector<std::uint8_t> wrapper;
    wrapper.push_back(0x0A);
    append_varint(wrapper, chain.size());
    wrapper.insert(wrapper.end(), chain.begin(), chain.end());
    chain.swap(wrapper);
  }

  UnpackerCore unpacker;
  CountingSink sink;
  XorShift64 rng(0xDEADBEEF);
  std::size_t pos = 0;
  while (pos < chain.size()) {
    unsigned chunk = 1u + rng.below(7);
    chunk = static_cast<unsigned>(std::min<std::size_t>(chunk, chain.size() - pos));
    ParseError error = unpacker.feed(sink, chain.data() + pos, chunk);
    if (!error.ok()) {
      std::fprintf(stderr, "deep chain error code=%s offset=%llu\n",
                   error_code_name(error.code),
                   static_cast<unsigned long long>(error.offset));
      return 1;
    }
    pos += chunk;
  }
  ParseError finish = unpacker.finish(sink);
  if (!finish.ok()) {
    std::fprintf(stderr, "deep chain finish error code=%s offset=%llu\n",
                 error_code_name(finish.code),
                 static_cast<unsigned long long>(finish.offset));
    return 1;
  }
  if (sink.begins != depth || sink.ends != depth) {
    std::fprintf(stderr, "deep chain counts mismatch begins=%llu ends=%llu depth=%u\n",
                 static_cast<unsigned long long>(sink.begins),
                 static_cast<unsigned long long>(sink.ends), depth);
    return 1;
  }
  std::printf("DEEP ok depth=%u chain_bytes=%zu\n", depth, chain.size());
  return 0;
}

int run_fuzz(unsigned count) {
  XorShift64 rng(0x123456789ABCDEF0ULL);
  for (unsigned iteration = 0; iteration < count; ++iteration) {
    std::size_t size = rng.below(4096);
    std::vector<std::uint8_t> blob(size);
    for (auto& byte : blob) byte = static_cast<std::uint8_t>(rng.next() & 0xFFu);

    UnpackerCore unpacker;
    CountingSink sink;
    std::size_t pos = 0;
    while (pos < blob.size()) {
      unsigned chunk = 1u + rng.below(257);
      chunk = static_cast<unsigned>(std::min<std::size_t>(chunk, blob.size() - pos));
      ParseError error = unpacker.feed(sink, blob.data() + pos, chunk);
      pos += chunk;
      if (!error.ok()) break;
    }
    if (pos == blob.size()) {
      (void)unpacker.finish(sink);
    }
  }
  std::printf("FUZZ ok iterations=%u\n", count);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::uint64_t bytes = 256ULL * 1024ULL * 1024ULL;
  unsigned depth = 20000;
  unsigned fuzz_count = 20000;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--bytes" && i + 1 < argc) bytes = std::strtoull(argv[++i], nullptr, 10);
    else if (arg == "--depth" && i + 1 < argc) depth = static_cast<unsigned>(std::atoi(argv[++i]));
    else if (arg == "--fuzz-count" && i + 1 < argc)
      fuzz_count = static_cast<unsigned>(std::atoi(argv[++i]));
    else if (arg == "--help" || arg == "-h") {
      std::fprintf(stderr, "usage: memory_stress [--bytes N] [--depth D] [--fuzz-count N]\n");
      return 0;
    }
  }

  if (int code = run_long_stream(bytes); code != 0) return code;
  if (int code = run_deep_chain(depth); code != 0) return code;
  if (int code = run_fuzz(fuzz_count); code != 0) return code;
  std::printf("MEMORY STRESS PASSED\n");
  return 0;
}
