#include "interval_audit.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sys/resource.h>
#include <vector>

using namespace interval_audit;
using Clock = std::chrono::steady_clock;

namespace {

uint64_t splitmix64(uint64_t& state) {
    uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

double elapsed_ms(Clock::time_point begin, Clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - begin).count();
}

uint64_t cpu_now_ns() {
    timespec value{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value);
    return static_cast<uint64_t>(value.tv_sec) * 1'000'000'000ULL +
           static_cast<uint64_t>(value.tv_nsec);
}

long peak_rss_mib() {
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return -1;
#ifdef __APPLE__
    return static_cast<long>(usage.ru_maxrss / (1024 * 1024));
#else
    return static_cast<long>(usage.ru_maxrss / 1024);
#endif
}

} // namespace

int main(int argc, char** argv) {
    const size_t initial_count = argc > 1 ? static_cast<size_t>(std::strtoull(argv[1], nullptr, 10))
                                          : 4'000'000ULL;
    const size_t update_count = 500'000ULL;
    const size_t query_count = 300'000ULL;
    constexpr int64_t coordinate_span = 3'000'000'000LL;

    uint64_t rng_state = 0x123456789abcdef0ULL;
    std::vector<IntervalInput> initial;
    initial.reserve(initial_count);

    for (size_t i = 0; i < initial_count; ++i) {
        int64_t start;
        int64_t end;
        if (i % 100 == 0) {
            start = 0;
            end = coordinate_span;
        } else {
            start = static_cast<int64_t>(splitmix64(rng_state) %
                                          static_cast<uint64_t>(coordinate_span));
            const uint64_t length = 1 + splitmix64(rng_state) % 200'000'000ULL;
            end = start + static_cast<int64_t>(length);
            if (end > coordinate_span) end = coordinate_span;
            if (end <= start) end = start + 1;
        }
        const int64_t weight = static_cast<int64_t>(1 + splitmix64(rng_state) % 16);
        initial.push_back({start, end, weight});
    }

    IntervalAudit audit(initial_count);

    const Clock::time_point total_begin = Clock::now();
    const uint64_t cpu_total_begin = cpu_now_ns();
    Clock::time_point phase_begin = Clock::now();
    const uint64_t cpu_build_begin = cpu_now_ns();
    audit.bulk_insert(std::move(initial));
    const Clock::time_point build_end = Clock::now();
    const double build_ms = elapsed_ms(phase_begin, build_end);
    const double cpu_build_ms =
        static_cast<double>(cpu_now_ns() - cpu_build_begin) / 1.0e6;

    uint64_t checksum = 0;
    phase_begin = Clock::now();
    const uint64_t cpu_update_begin = cpu_now_ns();
    double remove_ms = 0.0;
    double add_ms = 0.0;
    const char* update_mode = std::getenv("IA_UPDATE_MODE");
    for (size_t i = 0; i < update_count; ++i) {
        if (update_mode != nullptr && std::strcmp(update_mode, "remove_first") == 0) {
            const Clock::time_point operation_begin = Clock::now();
            if (!audit.remove(static_cast<uint64_t>(i))) checksum ^= 0xdeadbeefULL;
            remove_ms += elapsed_ms(operation_begin, Clock::now());
            continue;
        }
        if ((i & 1ULL) == 0) {
            const uint64_t id = static_cast<uint64_t>(i % initial_count);
            const Clock::time_point operation_begin = Clock::now();
            if (!audit.remove(id)) checksum ^= 0xdeadbeefULL;
            remove_ms += elapsed_ms(operation_begin, Clock::now());
        } else {
            const int64_t start = static_cast<int64_t>(
                splitmix64(rng_state) % static_cast<uint64_t>(coordinate_span));
            const uint64_t length = 1 + splitmix64(rng_state) % 100'000'000ULL;
            int64_t end = start + static_cast<int64_t>(length);
            if (end > coordinate_span) end = coordinate_span;
            if (end <= start) end = start + 1;
            const int64_t weight = static_cast<int64_t>(1 + splitmix64(rng_state) % 16);
            const Clock::time_point operation_begin = Clock::now();
            const uint64_t id = audit.add(start, end, weight);
            add_ms += elapsed_ms(operation_begin, Clock::now());
            checksum ^= id + static_cast<uint64_t>(weight);
        }
    }
    const Clock::time_point update_end = Clock::now();
    const double update_ms = elapsed_ms(phase_begin, update_end);
    const double cpu_update_ms =
        static_cast<double>(cpu_now_ns() - cpu_update_begin) / 1.0e6;
    std::printf("remove_ms=%.3f add_ms=%.3f\n", remove_ms, add_ms);

    phase_begin = Clock::now();
    const uint64_t cpu_query_begin = cpu_now_ns();
    for (size_t i = 0; i < query_count; ++i) {
        int64_t left;
        int64_t right;
        const int kind = static_cast<int>(i % 3);
        if (kind == 0) {
            left = 0;
            right = coordinate_span;
        } else if (kind == 1) {
            left = static_cast<int64_t>(
                splitmix64(rng_state) % static_cast<uint64_t>(coordinate_span));
            right = left + 1 + static_cast<int64_t>(splitmix64(rng_state) % 100'000ULL);
            if (right > coordinate_span) right = coordinate_span;
        } else {
            const int64_t point = static_cast<int64_t>(
                splitmix64(rng_state) % static_cast<uint64_t>(coordinate_span));
            left = point > 2000 ? point - 2000 : 0;
            right = point + 2000;
            if (right > coordinate_span) right = coordinate_span;
            if (left >= right) right = left + 1;
        }

        const AuditResult result = audit.query(left, right);
        checksum += static_cast<uint64_t>(result.max_weight);
        checksum += static_cast<uint64_t>(result.peak_time);
        checksum += result.covered_duration;
        checksum += static_cast<uint64_t>(result.overlap_count);
    }
    const Clock::time_point query_end = Clock::now();
    const double query_ms = elapsed_ms(phase_begin, query_end);
    const double total_ms = elapsed_ms(total_begin, query_end);
    const double cpu_query_ms =
        static_cast<double>(cpu_now_ns() - cpu_query_begin) / 1.0e6;
    const double cpu_total_ms = static_cast<double>(cpu_now_ns() - cpu_total_begin) / 1.0e6;

    std::printf("initial=%zu updates=%zu queries=%zu\n",
                initial_count, update_count, query_count);
    std::printf("build_ms=%.3f update_ms=%.3f query_ms=%.3f total_ms=%.3f\n",
                build_ms, update_ms, query_ms, total_ms);
    std::printf("cpu_build_ms=%.3f cpu_update_ms=%.3f cpu_query_ms=%.3f cpu_total_ms=%.3f\n",
                cpu_build_ms, cpu_update_ms, cpu_query_ms, cpu_total_ms);
    std::printf("peak_rss_mib=%ld active=%llu checksum=%016llx\n",
                peak_rss_mib(),
                static_cast<unsigned long long>(audit.active_count()),
                static_cast<unsigned long long>(checksum));
    return 0;
}
