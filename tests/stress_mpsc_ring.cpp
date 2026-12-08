// Extreme MPSC stress / correctness harness for gsb::MpscRing.
//
// 8 producer threads concurrently reserve variable-length frames, write a
// deterministic integrity stamp, and commit or cancel. The main thread is the
// single consumer: it validates every payload byte, per-producer sequence
// order, global ticket order and segment containment, then verifies the strict
// byte ledger at quiescence. Designed to be run under TSan and ASan with large
// frame counts and small capacities (frequent Full and wrap-around).

#include "gsb/mpsc_ring.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>

namespace {

std::atomic<int> g_validation_failures{0};
std::atomic<int> g_reported_failures{0};

void stress_check(bool condition, const char* expression, const char* file,
                  int line) {
  if (!condition) {
    g_validation_failures.fetch_add(1, std::memory_order_relaxed);
    if (g_reported_failures.fetch_add(1, std::memory_order_relaxed) < 20) {
      std::fprintf(stderr, "STRESS CHECK failed %s:%d: %s\n", file, line,
                   expression);
    }
  }
}

#define STRESS_CHECK(cond)                                                     \
  ::stress_check(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

unsigned char pattern_byte(std::uint64_t seed, std::uint32_t index) {
  std::uint64_t h = seed ^ (static_cast<std::uint64_t>(index) *
                            0x9E3779B97F4A7C15ULL);
  h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
  h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
  h ^= h >> 31;
  const unsigned shift = static_cast<unsigned>((index * 7u) & 56u);
  return static_cast<unsigned char>((h >> shift) & 0xFFu);
}

void write_u64_le(unsigned char* destination, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    destination[i] = static_cast<unsigned char>((value >> (8 * i)) & 0xFFu);
  }
}

std::uint64_t read_u64_le(const unsigned char* source) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(source[i]) << (8 * i);
  }
  return value;
}

struct Config {
  int producers = 8;
  std::uint64_t frames_per_producer = 100000;
  std::size_t capacity = 1u << 15;  // 32 KiB -> frequent wrap / full
  double cancel_rate = 0.15;
  std::uint32_t payload_max = 128;
  std::size_t batch_bytes = 1u << 20;
  std::size_t chunk = 4096;
  std::uint64_t seed = 0x5EED1234ULL;
};

struct ProducerCounters {
  std::atomic<std::uint64_t> committed{0};
  std::atomic<std::uint64_t> canceled{0};
  std::atomic<std::uint64_t> full_retries{0};
};

void producer_main(int producer_id, gsb::MpscRing& ring, const Config& config,
                  std::vector<ProducerCounters>& counters,
                  std::atomic<int>& start_gate,
                  std::atomic<int>& producers_done,
                  std::atomic<std::uint64_t>& total_committed,
                  std::atomic<std::uint64_t>& total_canceled) {
  std::mt19937_64 rng(config.seed +
                      static_cast<std::uint64_t>(producer_id) *
                          0x9E3779B97F4A7C15ULL);

  while (start_gate.load(std::memory_order_acquire) == 0) {
    gsb::cpu_relax();
  }

  gsb::Producer producer(ring, config.chunk);
  for (std::uint64_t index = 0; index < config.frames_per_producer; ++index) {
    const std::uint32_t length =
        static_cast<std::uint32_t>(rng() % (config.payload_max + 1));
    const std::uint64_t stamp =
        (static_cast<std::uint64_t>(producer_id) << 56) |
        (index & ((1ULL << 56) - 1ULL));

    gsb::Reservation reservation;
    std::uint64_t spins = 0;
    for (;;) {
      reservation = producer.reserve(length);
      if (reservation.valid()) {
        break;
      }
      if (reservation.error() == gsb::ReserveStatus::TooLarge) {
        std::fprintf(stderr, "producer %d: payload %u too large for cap %zu\n",
                     producer_id, length, ring.capacity());
        g_validation_failures.fetch_add(1, std::memory_order_relaxed);
        producers_done.fetch_add(1, std::memory_order_release);
        return;
      }
      counters[producer_id].full_retries.fetch_add(1,
                                                  std::memory_order_relaxed);
      if ((++spins & 0xFFu) == 0) {
        std::this_thread::yield();
      } else {
        gsb::cpu_relax();
      }
    }

    unsigned char* payload = reservation.bytes();
    if (length >= 8) {
      write_u64_le(payload, stamp);
      for (std::uint32_t k = 8; k < length; ++k) {
        payload[k] = pattern_byte(stamp, k);
      }
    } else {
      for (std::uint32_t k = 0; k < length; ++k) {
        payload[k] = pattern_byte(reservation.ticket(), k);
      }
    }

    const bool cancel =
        (rng() % 1000ULL) < static_cast<std::uint64_t>(config.cancel_rate *
                                                        1000.0);
    if (cancel) {
      reservation.cancel();
      counters[producer_id].canceled.fetch_add(1, std::memory_order_relaxed);
      total_canceled.fetch_add(1, std::memory_order_relaxed);
    } else {
      reservation.commit();
      counters[producer_id].committed.fetch_add(1, std::memory_order_relaxed);
      total_committed.fetch_add(1, std::memory_order_relaxed);
    }
  }

  producer.flush();
  producers_done.fetch_add(1, std::memory_order_release);
}

void print_usage(const char* argv0) {
  std::printf("usage: %s [--producers N] [--frames N] [--capacity BYTES] "
              "[--cancel F] [--payload-max N] [--batch-bytes N] [--seed S] "
              "[--quick]\n",
              argv0);
}

}  // namespace

int main(int argc, char** argv) {
  Config config;
  for (int i = 1; i < argc; ++i) {
    const char* arg = argv[i];
    auto next = [&](const char* name) -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value for %s\n", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (std::strcmp(arg, "--producers") == 0) {
      config.producers = std::atoi(next(arg));
    } else if (std::strcmp(arg, "--frames") == 0) {
      config.frames_per_producer =
          static_cast<std::uint64_t>(std::strtoull(next(arg), nullptr, 10));
    } else if (std::strcmp(arg, "--capacity") == 0) {
      config.capacity = static_cast<std::size_t>(
          std::strtoull(next(arg), nullptr, 10));
    } else if (std::strcmp(arg, "--cancel") == 0) {
      config.cancel_rate = std::atof(next(arg));
    } else if (std::strcmp(arg, "--payload-max") == 0) {
      config.payload_max =
          static_cast<std::uint32_t>(std::atoi(next(arg)));
    } else if (std::strcmp(arg, "--batch-bytes") == 0) {
      config.batch_bytes = static_cast<std::size_t>(
          std::strtoull(next(arg), nullptr, 10));
    } else if (std::strcmp(arg, "--chunk") == 0) {
      config.chunk = static_cast<std::size_t>(
          std::strtoull(next(arg), nullptr, 10));
    } else if (std::strcmp(arg, "--seed") == 0) {
      config.seed = std::strtoull(next(arg), nullptr, 10);
    } else if (std::strcmp(arg, "--quick") == 0) {
      config.producers = 8;
      config.frames_per_producer = 20000;
      config.capacity = 1u << 15;
      config.cancel_rate = 0.1;
      config.payload_max = 96;
    } else if (std::strcmp(arg, "--help") == 0 ||
               std::strcmp(arg, "-h") == 0) {
      print_usage(argv[0]);
      return 0;
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", arg);
      print_usage(argv[0]);
      return 2;
    }
  }

  if (config.producers <= 0 || config.producers > 255) {
    std::fprintf(stderr, "--producers must be in [1,255]\n");
    return 2;
  }
  if (config.payload_max > 4096) {
    config.payload_max = 4096;
  }

  gsb::MpscRing ring(config.capacity);
  if (config.payload_max > ring.max_payload_size()) {
    std::fprintf(stderr,
                 "payload-max %u exceeds ring max payload %zu (capacity %zu)\n",
                 config.payload_max, ring.max_payload_size(), ring.capacity());
    return 2;
  }

  std::printf("STRESS start producers=%d frames/producer=%llu total=%llu "
              "capacity=%zu (actual %zu) cancel=%.2f payload_max=%u\n",
              config.producers,
              static_cast<unsigned long long>(config.frames_per_producer),
              static_cast<unsigned long long>(
                  config.producers * config.frames_per_producer),
              config.capacity, ring.capacity(), config.cancel_rate,
              config.payload_max);
  std::printf("chunk=%zu\n", config.chunk);
  std::printf("hardware_concurrency=%u\n",
               std::thread::hardware_concurrency());

  std::vector<ProducerCounters> counters(static_cast<std::size_t>(
      config.producers));
  std::atomic<int> start_gate{0};
  std::atomic<int> producers_done{0};
  std::atomic<std::uint64_t> total_committed{0};
  std::atomic<std::uint64_t> total_canceled{0};

  std::vector<std::thread> threads;
  threads.reserve(static_cast<std::size_t>(config.producers));
  for (int p = 0; p < config.producers; ++p) {
    threads.emplace_back(producer_main, p, std::ref(ring), std::cref(config),
                         std::ref(counters), std::ref(start_gate),
                         std::ref(producers_done), std::ref(total_committed),
                         std::ref(total_canceled));
  }

  std::vector<std::uint64_t> last_sequence(
      static_cast<std::size_t>(config.producers), 0);
  std::vector<bool> have_sequence(static_cast<std::size_t>(config.producers),
                                 false);
  std::uint64_t last_ticket = 0;
  bool have_ticket = false;
  std::uint64_t delivered = 0;
  std::uint64_t wrap_batches = 0;
  std::uint64_t traversed_bytes = 0;
  std::uint64_t integrity_bytes = 0;

  const auto t0 = std::chrono::steady_clock::now();
  start_gate.store(1, std::memory_order_release);

  for (;;) {
    gsb::Batch batch = ring.poll(config.batch_bytes);
    traversed_bytes += batch.end_position() - batch.start_position();
    if (batch.segment_count() == 2) {
      ++wrap_batches;
    }

    for (const gsb::FrameView& frame : batch) {
      STRESS_CHECK(frame.size() <= config.payload_max);
      STRESS_CHECK(frame.data() != nullptr || frame.size() == 0);

      // Zero-copy containment inside one of the batch segments.
      bool inside = false;
      for (std::size_t s = 0; s < batch.segment_count(); ++s) {
        const unsigned char* begin =
            reinterpret_cast<const unsigned char*>(batch.segment_data(s));
        const unsigned char* end = begin + batch.segment_size(s);
        if (frame.bytes() >= begin &&
            frame.bytes() + frame.size() <= end) {
          inside = true;
          break;
        }
      }
      STRESS_CHECK(inside);

      if (have_ticket) {
        STRESS_CHECK(frame.ticket() > last_ticket);
      }
      last_ticket = frame.ticket();
      have_ticket = true;

      const unsigned char* bytes = frame.bytes();
      const std::uint32_t size = frame.size();
      if (size >= 8) {
        const std::uint64_t stamp = read_u64_le(bytes);
        const int producer = static_cast<int>((stamp >> 56) & 0xFFULL);
        const std::uint64_t sequence = stamp & ((1ULL << 56) - 1ULL);
        STRESS_CHECK(producer >= 0 && producer < config.producers);
        if (producer >= 0 && producer < config.producers) {
          if (have_sequence[producer]) {
            STRESS_CHECK(sequence > last_sequence[producer]);
          }
          last_sequence[producer] = sequence;
          have_sequence[producer] = true;
        }
        for (std::uint32_t k = 8; k < size; ++k) {
          STRESS_CHECK(bytes[k] == pattern_byte(stamp, k));
        }
        integrity_bytes += size;
      } else {
        for (std::uint32_t k = 0; k < size; ++k) {
          STRESS_CHECK(bytes[k] == pattern_byte(frame.ticket(), k));
        }
        integrity_bytes += size;
      }
      ++delivered;
    }

    batch.release();

    if (batch.frame_count() == 0 &&
        producers_done.load(std::memory_order_acquire) == config.producers) {
      break;
    }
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
  const std::uint64_t expected_total =
      static_cast<std::uint64_t>(config.producers) *
      config.frames_per_producer;
  std::uint64_t full_retries = 0;
  std::uint64_t committed_sum = 0;
  std::uint64_t canceled_sum = 0;
  for (const ProducerCounters& counter : counters) {
    full_retries += counter.full_retries.load(std::memory_order_relaxed);
    committed_sum += counter.committed.load(std::memory_order_relaxed);
    canceled_sum += counter.canceled.load(std::memory_order_relaxed);
  }

  STRESS_CHECK(delivered == total_committed.load());
  STRESS_CHECK(committed_sum == total_committed.load());
  STRESS_CHECK(canceled_sum == total_canceled.load());
  STRESS_CHECK(total_committed.load() + total_canceled.load() ==
               expected_total);
  STRESS_CHECK(traversed_bytes == ring.reserved_cursor());
  STRESS_CHECK(ring.consumed_cursor() == ring.reserved_cursor());
  STRESS_CHECK(ring.outstanding_bytes() == 0);
  STRESS_CHECK(g_validation_failures.load() == 0);

  std::printf("STRESS done seconds=%.3f delivered=%llu committed=%llu "
              "canceled=%llu full_retries=%llu wrap_batches=%llu "
              "traversed=%llu cursor=%llu integrity_bytes=%llu\n",
              seconds,
              static_cast<unsigned long long>(delivered),
              static_cast<unsigned long long>(total_committed.load()),
              static_cast<unsigned long long>(total_canceled.load()),
              static_cast<unsigned long long>(full_retries),
              static_cast<unsigned long long>(wrap_batches),
              static_cast<unsigned long long>(traversed_bytes),
              static_cast<unsigned long long>(ring.reserved_cursor()),
              static_cast<unsigned long long>(integrity_bytes));
  std::printf("STRESS throughput=%.0f frames/s failures=%d\n",
              delivered / seconds, g_validation_failures.load());

  if (g_validation_failures.load() != 0) {
    std::fprintf(stderr, "STRESS FAILED with %d validation failures\n",
                 g_validation_failures.load());
    return 1;
  }
  std::printf("STRESS OK\n");
  return 0;
}
