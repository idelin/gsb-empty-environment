// Throughput benchmark for gsb::MpscRing.
//
// Default profile "contended" matches the acceptance scenario: 8 producer threads
// hammer a small fixed-capacity ring (frequent Full retries and high wrap
// frequency) while one consumer batches zero-copy frames and folds every payload
// byte into a checksum. Reports aggregate frames/s and optionally enforces a
// floor via --require-fps.

#include "gsb/mpsc_ring.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

struct BenchConfig {
  std::string profile = "contended";
  int producers = 8;
  std::uint64_t frames_per_producer = 2'000'000;
  std::uint32_t payload = 64;
  std::size_t capacity = 1u << 16;  // 64 KiB
  std::size_t batch_bytes = 1u << 20;
  std::size_t chunk = 4096;
  double require_fps = 0.0;
};

struct alignas(gsb::kCacheLine) RetryCounter {
  std::atomic<std::uint64_t> value{0};
};

std::uint64_t fold_payload(const unsigned char* data, std::uint32_t size,
                           std::uint64_t checksum) {
  std::uint32_t words = size / 8;
  for (std::uint32_t w = 0; w < words; ++w) {
    std::uint64_t word = 0;
    std::memcpy(&word, data + static_cast<std::size_t>(w) * 8, sizeof(word));
    checksum ^= word + 0x9E3779B97F4A7C15ULL + (checksum << 1) +
                (checksum >> 7);
  }
  for (std::uint32_t k = words * 8; k < size; ++k) {
    checksum = checksum * 131ULL + data[k] + 0x9E37ULL;
  }
  return checksum;
}

void producer_thread(int producer_id, gsb::MpscRing& ring,
                    const BenchConfig& config, std::atomic<int>& gate,
                    std::atomic<int>& ready,
                    std::vector<RetryCounter>& retry_counters) {
  ready.fetch_add(1, std::memory_order_release);
  while (gate.load(std::memory_order_acquire) == 0) {
    gsb::cpu_relax();
  }

  gsb::Producer producer(ring, config.chunk);
  const unsigned char fill_byte =
      static_cast<unsigned char>(0xA0u + static_cast<unsigned>(producer_id));
  for (std::uint64_t i = 0; i < config.frames_per_producer; ++i) {
    gsb::Reservation reservation;
    std::uint64_t spins = 0;
    for (;;) {
      reservation = producer.reserve(config.payload);
      if (reservation.valid()) {
        break;
      }
      if (reservation.error() == gsb::ReserveStatus::TooLarge) {
        std::fprintf(stderr, "bench: payload %u too large\n",
                     config.payload);
        std::exit(2);
      }
      retry_counters[static_cast<std::size_t>(producer_id)].value.fetch_add(
          1, std::memory_order_relaxed);
      ++spins;
      if ((spins & 0xFu) == 0) {
        std::this_thread::yield();
      } else {
        gsb::cpu_relax();
      }
    }
    std::memset(reservation.bytes(), fill_byte, config.payload);
    reservation.commit();
  }
  producer.flush();
}

void apply_profile(BenchConfig& config) {
  if (config.profile == "contended") {
    config.producers = 8;
    config.frames_per_producer = 2'000'000;
    config.payload = 64;
    config.capacity = 1u << 16;
    // A modest payload quota makes the consumer ack short, regular batches;
    // this keeps the write-full/wrap pipeline steady and the measurement stable.
    config.batch_bytes = 4096;
    config.chunk = 4096;
  } else if (config.profile == "peak") {
    config.producers = 8;
    config.frames_per_producer = 1'000'000;
    config.payload = 128;
    config.capacity = 1u << 20;
    config.batch_bytes = 1u << 20;
  } else if (config.profile == "wrap") {
    config.producers = 8;
    config.frames_per_producer = 2'000'000;
    config.payload = 32;
    config.capacity = 4096;
    config.batch_bytes = 1u << 20;
  } else if (config.profile != "custom") {
    std::fprintf(stderr, "unknown profile: %s (contended|peak|wrap|custom)\n",
                 config.profile.c_str());
    std::exit(2);
  }
}

void print_usage(const char* argv0) {
  std::printf(
      "usage: %s [--profile contended|peak|wrap|custom] [--producers N] "
      "[--frames N] [--payload BYTES] [--capacity BYTES] [--batch-bytes N] "
      "[--require-fps N] [--quick]\n",
      argv0);
}

}  // namespace

int main(int argc, char** argv) {
  BenchConfig config;
  bool quick = false;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    auto value = [&](const std::string& name) -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value for %s\n", name.c_str());
        std::exit(2);
      }
      return argv[++i];
    };
    if (arg == "--profile") {
      config.profile = value(arg);
    } else if (arg == "--producers") {
      config.producers = std::atoi(value(arg).c_str());
    } else if (arg == "--frames") {
      config.frames_per_producer =
          std::strtoull(value(arg).c_str(), nullptr, 10);
    } else if (arg == "--payload") {
      config.payload = static_cast<std::uint32_t>(
          std::strtoul(value(arg).c_str(), nullptr, 10));
    } else if (arg == "--capacity") {
      config.capacity = static_cast<std::size_t>(
          std::strtoull(value(arg).c_str(), nullptr, 10));
    } else if (arg == "--batch-bytes") {
      config.batch_bytes = static_cast<std::size_t>(
          std::strtoull(value(arg).c_str(), nullptr, 10));
    } else if (arg == "--chunk") {
      config.chunk = static_cast<std::size_t>(
          std::strtoull(value(arg).c_str(), nullptr, 10));
    } else if (arg == "--require-fps") {
      config.require_fps = std::atof(value(arg).c_str());
    } else if (arg == "--quick") {
      quick = true;
    } else if (arg == "--help" || arg == "-h") {
      print_usage(argv[0]);
      return 0;
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
      print_usage(argv[0]);
      return 2;
    }
  }

  apply_profile(config);
  if (quick) {
    config.frames_per_producer = 2000;
    config.require_fps = 0.0;
  }
  if (config.producers <= 0) {
    std::fprintf(stderr, "--producers must be positive\n");
    return 2;
  }

  gsb::MpscRing ring(config.capacity);
  if (config.payload > ring.max_payload_size()) {
    std::fprintf(stderr, "payload %u exceeds max payload %zu\n",
                 config.payload, ring.max_payload_size());
    return 2;
  }

  const std::uint64_t target =
      static_cast<std::uint64_t>(config.producers) *
      config.frames_per_producer;

  std::printf("BENCH profile=%s producers=%d frames/producer=%llu total=%llu "
              "payload=%u capacity=%zu(actual %zu) batch_bytes=%zu "
              "chunk=%zu hw_concurrency=%u\n",
              config.profile.c_str(), config.producers,
              static_cast<unsigned long long>(config.frames_per_producer),
              static_cast<unsigned long long>(target), config.payload,
              config.capacity, ring.capacity(), config.batch_bytes,
              config.chunk,
              std::thread::hardware_concurrency());

  std::atomic<int> gate{0};
  std::atomic<int> ready{0};
  std::vector<RetryCounter> retry_counters(
      static_cast<std::size_t>(config.producers));
  std::vector<std::thread> threads;
  threads.reserve(static_cast<std::size_t>(config.producers));
  for (int p = 0; p < config.producers; ++p) {
    threads.emplace_back(producer_thread, p, std::ref(ring),
                         std::cref(config), std::ref(gate), std::ref(ready),
                         std::ref(retry_counters));
  }

  std::uint64_t received = 0;
  std::uint64_t wrap_batches = 0;
  std::uint64_t checksum = 0x123456789ABCDEF0ULL;

  // Wait until every producer is alive and parked on the start gate so timing
  // does not include thread-creation/scheduling skew.
  while (ready.load(std::memory_order_acquire) < config.producers) {
    gsb::cpu_relax();
  }
  const auto t0 = std::chrono::steady_clock::now();
  gate.store(1, std::memory_order_release);

  while (received < target) {
    gsb::Batch batch = ring.poll(config.batch_bytes);
    if (batch.segment_count() == 2) {
      ++wrap_batches;
    }
    for (const gsb::FrameView& frame : batch) {
      checksum = fold_payload(frame.bytes(), frame.size(), checksum);
      ++received;
    }
    batch.release();
    if (batch.frame_count() == 0) {
      gsb::cpu_relax();
    }
  }
  const auto t1 = std::chrono::steady_clock::now();

  for (std::thread& thread : threads) {
    thread.join();
  }

  const double seconds =
      std::chrono::duration<double>(t1 - t0).count();
  const double fps = static_cast<double>(received) / seconds;
  const double payload_mib =
      static_cast<double>(received) * static_cast<double>(config.payload) /
      (1024.0 * 1024.0);
  std::uint64_t full_retries = 0;
  for (const RetryCounter& counter : retry_counters) {
    full_retries += counter.value.load(std::memory_order_relaxed);
  }

  std::printf("BENCH_RESULT profile=%s frames=%llu seconds=%.4f fps=%.0f "
              "payload_MiB=%.1f full_retries=%llu wrap_batches=%llu "
              "checksum=%016llx\n",
              config.profile.c_str(),
              static_cast<unsigned long long>(received), seconds, fps,
              payload_mib,
              static_cast<unsigned long long>(full_retries),
              static_cast<unsigned long long>(wrap_batches),
              static_cast<unsigned long long>(checksum));
  std::printf("BENCH_GATE required=%.0f actual=%.0f %s\n",
              config.require_fps, fps,
              (config.require_fps <= 0.0 || fps >= config.require_fps)
                  ? "PASS"
                  : "FAIL");

  if (config.require_fps > 0.0 && fps < config.require_fps) {
    std::fprintf(stderr, "throughput gate failed: %.0f < %.0f fps\n", fps,
                 config.require_fps);
    return 1;
  }
  return 0;
}
