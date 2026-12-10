// Single-core throughput and resident-memory stability benchmark.
//
// Feed one reusable, self-contained valid stream template repeatedly through
// UnpackerCore with a non-allocating counting sink. The template is a concatenation
// of complete top-level metric frames, so cyclic repetition models one very long
// stream without ever growing parser state or buffering the whole flow.
//
// Usage: bench_throughput [--bytes N] [--pattern mixed|tiny] [--check MBPS]

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "gsb/stream_unpacker.hpp"
#include "rss_sample.hpp"

using namespace gsb::unpack;

namespace {

struct CountingSink {
  std::uint64_t events = 0;
  std::uint64_t checksum = 0;

  void on_event(const Event& event) {
    ++events;
    checksum += event.field + event.value + event.offset + event.end +
                static_cast<std::uint64_t>(event.kind);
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

void append_key(std::vector<std::uint8_t>& out, std::uint64_t field, WireType wire) {
  append_varint(out, (field << 3) | static_cast<std::uint64_t>(wire));
}

void append_fixed_le(std::vector<std::uint8_t>& out, std::uint64_t value, unsigned width) {
  for (unsigned i = 0; i < width; ++i) {
    out.push_back(static_cast<std::uint8_t>((value >> (8u * i)) & 0xFFu));
  }
}

// One realistic metric frame: top-level field 1 is a length-delimited record
// containing varint metrics, fixed scalars and a nested sub-record.
std::vector<std::uint8_t> build_mixed_template(std::size_t target_size) {
  std::vector<std::uint8_t> templ;
  templ.reserve(target_size + 4096);
  std::uint64_t metric_id = 1;
  while (templ.size() < target_size) {
    std::vector<std::uint8_t> record;
    append_key(record, 1, WireType::Varint);
    append_varint(record, metric_id);
    append_key(record, 2, WireType::Varint);
    append_varint(record, metric_id * 0x9E3779B1ULL + 7ULL);
    append_key(record, 3, WireType::Fixed64);
    append_fixed_le(record, 0x3FF0000000000000ULL ^ metric_id, 8);
    append_key(record, 4, WireType::Fixed32);
    append_fixed_le(record, static_cast<std::uint32_t>(metric_id * 2654435761u), 4);
    append_key(record, 5, WireType::Varint);
    append_varint(record, metric_id % 1024);

    std::vector<std::uint8_t> nested;
    append_key(nested, 1, WireType::Varint);
    append_varint(nested, metric_id & 0xFFFFu);
    append_key(nested, 2, WireType::Varint);
    append_varint(nested, metric_id * 3u);
    append_key(record, 6, WireType::LengthDelimited);
    append_varint(record, nested.size());
    record.insert(record.end(), nested.begin(), nested.end());

    append_key(templ, 1, WireType::LengthDelimited);
    append_varint(templ, record.size());
    templ.insert(templ.end(), record.begin(), record.end());
    ++metric_id;
  }
  return templ;
}

std::vector<std::uint8_t> build_tiny_template(std::size_t target_size) {
  std::vector<std::uint8_t> templ;
  templ.reserve(target_size);
  while (templ.size() + 2 <= target_size) {
    templ.push_back(0x08);  // field 1, wire type 0
    templ.push_back(0x01);  // value 1
  }
  return templ;
}

struct Options {
  std::uint64_t bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
  bool tiny = false;
  double check_mbps = 0.0;
};

Options parse_args(int argc, char** argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--bytes" && i + 1 < argc) {
      options.bytes = std::strtoull(argv[++i], nullptr, 10);
    } else if (arg == "--pattern" && i + 1 < argc) {
      std::string pattern = argv[++i];
      options.tiny = (pattern == "tiny");
    } else if (arg == "--check" && i + 1 < argc) {
      options.check_mbps = std::strtod(argv[++i], nullptr);
    } else if (arg == "--help" || arg == "-h") {
      std::fprintf(stderr, "usage: bench_throughput [--bytes N] [--pattern mixed|tiny] "
                           "[--check MBPS]\n");
      std::exit(0);
    }
  }
  return options;
}

}  // namespace

int main(int argc, char** argv) {
  const Options options = parse_args(argc, argv);

  const std::size_t template_target = options.tiny ? (64u * 1024u) : (1u << 20);
  std::vector<std::uint8_t> templ = options.tiny ? build_tiny_template(template_target)
                                                : build_mixed_template(template_target);

  const std::uint64_t repetitions = std::max<std::uint64_t>(
      1, options.bytes / static_cast<std::uint64_t>(templ.size()));
  const std::uint64_t total_bytes = repetitions * static_cast<std::uint64_t>(templ.size());
  constexpr std::size_t kChunk = 64u * 1024u;

  UnpackerCore unpacker;
  CountingSink sink;

  const std::uint64_t rss_start = gsb::test_util::current_rss_bytes();
  std::vector<std::uint64_t> rss_samples;
  rss_samples.push_back(rss_start);
  std::uint64_t next_sample_at = 256ULL * 1024ULL * 1024ULL;

  const auto start_time = std::chrono::steady_clock::now();
  std::uint64_t processed = 0;
  for (std::uint64_t repetition = 0; repetition < repetitions; ++repetition) {
    std::size_t offset = 0;
    while (offset < templ.size()) {
      const std::size_t chunk = std::min(kChunk, templ.size() - offset);
      ParseError error = unpacker.feed(sink, templ.data() + offset, chunk);
      if (!error.ok()) {
        std::fprintf(stderr, "BENCH PARSE ERROR code=%s offset=%llu: %s\n",
                     error_code_name(error.code),
                     static_cast<unsigned long long>(error.offset), error.message);
        return 3;
      }
      offset += chunk;
      processed += chunk;
      if (processed >= next_sample_at) {
        rss_samples.push_back(gsb::test_util::current_rss_bytes());
        next_sample_at += 256ULL * 1024ULL * 1024ULL;
      }
    }
  }
  ParseError finish_error = unpacker.finish(sink);
  const auto end_time = std::chrono::steady_clock::now();
  if (!finish_error.ok()) {
    std::fprintf(stderr, "BENCH FINISH ERROR code=%s offset=%llu: %s\n",
                 error_code_name(finish_error.code),
                 static_cast<unsigned long long>(finish_error.offset), finish_error.message);
    return 3;
  }

  const double seconds = std::chrono::duration<double>(end_time - start_time).count();
  const double mb_per_second = static_cast<double>(total_bytes) / seconds / 1.0e6;
  const double mib_per_second = static_cast<double>(total_bytes) / seconds / (1024.0 * 1024.0);
  const std::uint64_t rss_end = gsb::test_util::current_rss_bytes();
  std::uint64_t rss_max = 0;
  for (std::uint64_t sample : rss_samples) rss_max = std::max(rss_max, sample);

  std::printf("BENCH pattern=%s bytes=%llu (reps=%llu template=%zu) time=%.4fs "
              "throughput=%.1f MB/s (%.1f MiB/s) events=%llu checksum=%llu\n",
              options.tiny ? "tiny" : "mixed",
              static_cast<unsigned long long>(total_bytes),
              static_cast<unsigned long long>(repetitions), templ.size(), seconds,
              mb_per_second, mib_per_second,
              static_cast<unsigned long long>(sink.events),
              static_cast<unsigned long long>(sink.checksum));
  std::printf("RSS start=%llu end=%llu max-sampled=%llu bytes (samples=%zu)\n",
              static_cast<unsigned long long>(rss_start),
              static_cast<unsigned long long>(rss_end),
              static_cast<unsigned long long>(rss_max), rss_samples.size());

  if (options.check_mbps > 0.0 && mb_per_second < options.check_mbps) {
    std::fprintf(stderr, "THRESHOLD FAIL: %.1f MB/s < required %.1f MB/s\n",
                 mb_per_second, options.check_mbps);
    return 1;
  }
  return 0;
}
