#include "../native/seqclosed_core.cpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <sys/resource.h>
#include <vector>

using seqclosed::OutputResult;
using seqclosed::Request;

static uint64_t env_u64(const char* name, uint64_t fallback) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') return fallback;
    return std::strtoull(value, nullptr, 10);
}

struct Rng {
    uint64_t state = 0x123456789abcdef0ULL;
    uint32_t next_u32() {
        uint64_t x = state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state = x;
        return static_cast<uint32_t>(x >> 32);
    }
    uint32_t below(uint32_t bound) { return next_u32() % bound; }
};

static double elapsed_ms(std::chrono::steady_clock::time_point start,
                         std::chrono::steady_clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - start).count();
}

int main() {
    const uint64_t sequence_count = env_u64("NSEQ", 1'000'000);
    const uint64_t target_events = env_u64("TOTAL", 12'000'000);
    const uint64_t long_count = env_u64("LONG", 100'000);
    const uint64_t long_length = env_u64("LONG_LEN", 100);
    const uint64_t min_support = env_u64("MIN_SUP", 1'000);
    const int max_length = static_cast<int>(env_u64("MAX_LEN", 8));
    const uint64_t max_gap = env_u64("MAX_GAP", 3);
    const bool gap_enabled = env_u64("GAP_ENABLED", 1) != 0;
    const char* gen_mode = std::getenv("GEN_MODE");
    const bool repeat_mode = gen_mode != nullptr && std::string(gen_mode) == "repeat";

    Rng rng;
    std::vector<uint32_t> events;
    std::vector<uint64_t> offsets;
    events.reserve(static_cast<size_t>(target_events));
    offsets.reserve(static_cast<size_t>(sequence_count + 1));
    offsets.push_back(0);

    const uint64_t long_events = long_count * long_length;
    const uint64_t short_count = sequence_count - long_count;
    const uint64_t short_events = target_events - long_events;
    const uint64_t short_average = short_events / short_count;

    auto add_event = [&](uint32_t event) { events.push_back(event); };

    for (uint64_t sequence = 0; sequence < sequence_count; ++sequence) {
        if (sequence < long_count) {
            if (repeat_mode) {
                static const uint32_t block[] = {0, 0, 0, 0, 0, 0, 0, 1, 2, 3};
                for (uint64_t i = 0; i < long_length; ++i) {
                    add_event(block[i % 10]);
                }
            } else {
                for (uint64_t i = 0; i < long_length; ++i) {
                    uint32_t roll = rng.below(100);
                    if (roll < 45) {
                        add_event(0);
                    } else if (roll < 75) {
                        add_event(1 + rng.below(9));
                    } else {
                        add_event(10 + rng.below(49'990));
                    }
                }
            }
        } else {
            uint64_t length = short_average;
            if (rng.below(100) < 35) length += rng.below(4);
            if (rng.below(100) < 20 && length > 1) --length;
            for (uint64_t i = 0; i < length; ++i) {
                uint32_t roll = rng.below(100);
                if (roll < 30) {
                    add_event(0);
                } else if (roll < 65) {
                    add_event(1 + rng.below(20));
                } else {
                    add_event(1 + rng.below(49'999));
                }
            }
        }
        offsets.push_back(static_cast<uint64_t>(events.size()));
    }

    std::fprintf(stderr, "generated sequences=%llu events=%zu zero=%.1f%%\n",
                 static_cast<unsigned long long>(sequence_count), events.size(),
                 100.0 * std::count(events.begin(), events.end(), 0) /
                     static_cast<double>(events.size()));

    Request request{};
    request.events = events.data();
    request.offsets = offsets.data();
    request.sequence_count = sequence_count;
    request.min_support = min_support;
    request.max_length = max_length;
    request.max_gap = max_gap;
    request.gap_enabled = gap_enabled ? 1 : 0;
    request.gap_distance_mode = 0;

    OutputResult output{};
    auto start = std::chrono::steady_clock::now();
    int rc = seqclosed_mine_u32(&request, &output);
    auto end = std::chrono::steady_clock::now();
    if (rc != 0) {
        std::fprintf(stderr, "mining failed: %s\n", seqclosed_last_error());
        return 1;
    }
    const double ms = elapsed_ms(start, end);

    struct rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    std::printf("mine_ms=%.3f patterns=%llu maxrss_mb=%.1f\n", ms,
                static_cast<unsigned long long>(output.count),
                static_cast<double>(usage.ru_maxrss) / 1024.0 / 1024.0);
    for (uint64_t i = 0; i < output.count && i < 30; ++i) {
        const auto& record = output.patterns[i];
        std::printf("%llu\t%.3f\t",
                    static_cast<unsigned long long>(record.support),
                    record.first_position_mean);
        for (uint64_t j = 0; j < record.pattern_length; ++j) {
            if (j) std::printf(",");
            std::printf("%u", record.pattern[j]);
        }
        std::printf("\n");
    }

    seqclosed_free_result(&output);
    return 0;
}
