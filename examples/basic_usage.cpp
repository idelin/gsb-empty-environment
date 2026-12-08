// Minimal embeddable usage example for gsb::SlidingWindowStats.
//
// Build with the project (the `gsb_example` target) or compile directly:
//   clang++ -std=c++20 -O2 -Iinclude examples/basic_usage.cpp \
//       src/sliding_window_stats.cpp -o gsb_example

#include "gsb/sliding_window_stats.hpp"

#include <cmath>
#include <cstdio>

int main() {
    // Timestamps are arbitrary int64 ticks (here: nanoseconds). A bucket
    // width of 1'000'000 keeps roughly one sample per millisecond in this
    // toy stream; any positive width is correct.
    gsb::SlidingWindowStats engine(gsb::WindowConfig{/*bucket_ticks=*/1'000'000});

    // Writes arrive out of timestamp order and include repeated timestamps,
    // negative zero and a skewed all-equal tail.
    engine.insert(1'000'000, 10.0);
    engine.insert(3'000'000, 30.0);
    engine.insert(2'000'000, 20.0);  // out of order
    engine.insert(2'000'000, -0.0);   // normalized to +0.0
    engine.insert(4'000'000, 100.0);

    // Advance the watermark: samples with ts <= 1'500'000 are evicted.
    engine.advance_watermark(1'500'000);

    // Exact statistics for an arbitrary inclusive sub-interval.
    const gsb::WindowStats stats = engine.query(1'500'000, 4'000'000);
    std::printf("count=%llu sum=%.1f min=%.1f max=%.1f\n",
                static_cast<unsigned long long>(stats.count), stats.sum,
                stats.min, stats.max);
    std::printf("p50=%.4f p95=%.4f p99=%.4f\n", stats.p50, stats.p95,
                stats.p99);
    std::printf("quantile(0.25)=%.4f\n",
                engine.quantile(1'500'000, 4'000'000, 0.25));

    // Empty / inverted intervals are well defined.
    const gsb::WindowStats empty = engine.query(0, 999);
    std::printf("empty count=%llu isnan(p99)=%d\n",
                static_cast<unsigned long long>(empty.count),
                std::isnan(empty.p99) ? 1 : 0);

    std::printf("live=%llu buckets=%llu window_bytes=%zu\n",
                static_cast<unsigned long long>(engine.size()),
                static_cast<unsigned long long>(engine.bucket_count()),
                engine.window_bytes());
    return 0;
}
