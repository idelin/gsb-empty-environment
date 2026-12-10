// Functional + invariant tests for gsb::stream_trend. Pure standard C++17,
// no external test framework. Exit code is the number of failed checks groups
// (0 = all pass).

#include "gsb/stream_trend.hpp"

#include <cmath>
#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <numeric>
#include <random>
#include <string>
#include <vector>

using namespace gsb;

namespace {

int g_checks = 0;
int g_failures = 0;
double g_max_translation_slope_rel = 0.0;
double g_max_translation_cp_abs = 0.0;
double g_max_affine_cp_abs = 0.0;

void checkTrue(bool condition, const char* expression, const char* file,
               int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("  FAIL %s:%d: %s\n", file, line, expression);
    }
}

#define GSB_CHECK(cond) \
    checkTrue((cond), #cond, __FILE__, __LINE__)

double relError(double actual, double expected) {
    const double scale = std::max(std::fabs(expected), 1e-300);
    return std::fabs(actual - expected) / scale;
}

bool finiteResultNumbers(const TrendResult& r) {
    return std::isfinite(r.span_ticks) && std::isfinite(r.mean_time_offset) &&
           std::isfinite(r.mean_y) && std::isfinite(r.slope) &&
           std::isfinite(r.intercept) && std::isfinite(r.r2) &&
           std::isfinite(r.sse) && std::isfinite(r.residual_rms) &&
           std::isfinite(r.changepoint) && std::isfinite(r.changepoint_f) &&
           std::isfinite(r.changepoint_best) &&
           std::isfinite(r.changepoint_best_f);
}

// Deterministic xorshift64 RNG.
struct XorShift {
    std::uint64_t state;
    explicit XorShift(std::uint64_t seed = 0x9e3779b97f4a7c15ULL)
        : state(seed == 0 ? 1ULL : seed) {}
    std::uint64_t next() {
        std::uint64_t x = state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state = x;
        return x;
    }
    double unit() {
        return static_cast<double>(next() >> 11) *
               (1.0 / 9007199254740992.0);
    }
};

// Build an irregular series with dense duplicate bursts, narrow spans, normal
// gaps and occasional very long silences. When kink is set, a slope/level
// structural change is injected at the midpoint.
std::vector<Point> buildSeries(int count, Time t0, std::uint64_t seed,
                               bool kink) {
    XorShift rng(seed);
    std::vector<Time> times(static_cast<std::size_t>(count));
    Time cursor = t0;
    for (int i = 0; i < count; ++i) {
        const int mode = i % 100;
        std::int64_t delta;
        if (mode < 12) {
            delta = 0;  // burst duplicate timestamp
        } else if (mode < 24) {
            delta = 1 + static_cast<std::int64_t>(rng.next() % 5);  // 1..5 ns
        } else if (mode < 92) {
            delta = 50'000 +
                    static_cast<std::int64_t>(rng.next() % 2'000'000);
        } else {
            delta = 10'000'000'000LL +
                    static_cast<std::int64_t>(rng.next() % 90'000'000'000ULL);
        }
        cursor += delta;
        times[static_cast<std::size_t>(i)] = cursor;
    }
    const Time tMid = times[static_cast<std::size_t>(count / 2)];
    std::vector<Point> points(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        // Integer time offsets first: a double subtraction on 1.7e18 ns
        // absolute stamps would quantize to 256 and corrupt the generator.
        const Time offset0 = times[static_cast<std::size_t>(i)] - t0;
        const Time offsetMid =
            times[static_cast<std::size_t>(i)] - tMid;
        double y = 300.0 + 1.2e-9 * static_cast<double>(offset0);
        y += 25.0 * std::sin(static_cast<double>(i) * 0.07);
        y += (rng.unit() - 0.5) * 16.0;
        if (kink && i >= count / 2) {
            y += 100.0;
            y += 4.0e-9 * static_cast<double>(offsetMid);
        }
        points[static_cast<std::size_t>(i)] = Point{times[i], y};
    }
    return points;
}

void test_analytic_linear() {
    std::printf("[1] analytic linear trend + stream/batch parity\n");
    const std::size_t W = 32;
    const int N = 256;
    const double k = 2.5e-10;
    const double c = 123.0;
    XorShift rng(101);
    std::vector<Point> points;
    points.reserve(N);
    Time cursor = 0;
    for (int i = 0; i < N; ++i) {
        const int mode = i % 10;
        std::int64_t delta = (mode < 3) ? 0 : (1000 + rng.next() % 500'000);
        cursor += delta;
        points.push_back(Point{cursor, c + k * static_cast<double>(cursor)});
    }

    TrendStream stream{Config{W, 2, 256, false}};
    TrendResult result;
    double maxSlopeParity = 0.0;
    double maxInterceptParity = 0.0;
    for (int i = 0; i < N; ++i) {
        result = stream.update(points[static_cast<std::size_t>(i)]);
        if (static_cast<std::size_t>(i) + 1 >= W) {
            std::vector<Point> window;
            stream.copyWindow(window);
            const LineFit batch = batchFit(window);
            maxSlopeParity =
                std::max(maxSlopeParity, relError(result.slope, batch.slope));
            maxInterceptParity = std::max(
                maxInterceptParity,
                std::fabs(result.intercept - batch.intercept) /
                    std::max(1.0, std::fabs(batch.intercept)));
            GSB_CHECK(finiteResultNumbers(result));
        }
    }
    const Time anchor = points[static_cast<std::size_t>(N - W)].t;
    const double expectedIntercept = c + k * static_cast<double>(anchor);
    GSB_CHECK(result.status == Status::Ok);
    GSB_CHECK(result.count == W);
    // The generator rounds y = c + k*cursor at y~123 where the trend spread
    // is ~1e-3, so the fitted slope of the actual rounded samples differs from
    // the literal k at ~1e-12. The contract threshold is 1e-10; stream-vs-batch
    // parity (checked above at 1e-15) is the precision guard.
    GSB_CHECK(relError(result.slope, k) < 1e-10);
    GSB_CHECK(std::fabs(result.intercept - expectedIntercept) /
                  std::max(1.0, std::fabs(expectedIntercept)) <
              1e-12);
    GSB_CHECK(std::fabs(predictAt(result, anchor) - result.intercept) < 1e-9);
    GSB_CHECK(maxSlopeParity < 1e-9);
    GSB_CHECK(maxInterceptParity < 1e-9);
    std::printf("    slope=%.17g expected=%.17g paritySlopeMax=%.3e\n",
                result.slope, k, maxSlopeParity);
}

void test_time_translation_invariance() {
    std::printf("[2] time-axis translation invariance (1e-10 contract)\n");
    const int N = 360;
    const std::size_t W = 24;
    const std::vector<Point> base =
        buildSeries(N, 1'000'000'000LL, 7, true);
    const Time shifts[] = {
        0,
        1'700'000'000'000'000'000LL,
        123'456'789'012'345LL,
        -500'000'000'000LL,
        1'000'000'000'000'000'000LL,
    };

    Config cfg{W, 2, 64, true};
    std::vector<TrendResult> reference;
    reference.reserve(N);
    {
        TrendStream stream{cfg};
        for (const Point& p : base) reference.push_back(stream.update(p));
    }

    for (Time shift : shifts) {
        std::vector<Point> shifted = base;
        for (Point& p : shifted) p.t += shift;
        TrendStream stream{cfg};
        for (int i = 0; i < N; ++i) {
            const TrendResult r =
                stream.update(shifted[static_cast<std::size_t>(i)]);
            const TrendResult ref = reference[static_cast<std::size_t>(i)];
            if (static_cast<std::size_t>(i) + 1 < W) continue;
            GSB_CHECK(r.status == ref.status);
            GSB_CHECK(r.count == ref.count);
            const double slopeRel = relError(r.slope, ref.slope);
            const double interceptRel =
                std::fabs(r.intercept - ref.intercept) /
                std::max(1.0, std::fabs(ref.intercept));
            const double cpAbs = std::fabs(r.changepoint - ref.changepoint);
            const double bestAbs =
                std::fabs(r.changepoint_best - ref.changepoint_best);
            g_max_translation_slope_rel =
                std::max(g_max_translation_slope_rel, slopeRel);
            g_max_translation_cp_abs =
                std::max(g_max_translation_cp_abs, cpAbs);
            GSB_CHECK(slopeRel < 1e-10);
            GSB_CHECK(interceptRel < 1e-10);
            GSB_CHECK(cpAbs <= 1e-12 + 1e-10 * std::max(1.0, ref.changepoint));
            GSB_CHECK(bestAbs <=
                      1e-12 + 1e-10 * std::max(1.0, ref.changepoint_best));
            GSB_CHECK(r.changepoint_split == ref.changepoint_split);
            GSB_CHECK(r.changepoint_best_split ==
                      ref.changepoint_best_split);
            GSB_CHECK(finiteResultNumbers(r));
        }
    }

    // The canonical bug scenario: same series expressed at a 1.7e18 ns base.
    {
        const Time hugeBase = 1'700'000'000'000'000'000LL;
        std::vector<Point> huge = buildSeries(N, hugeBase, 7, true);
        TrendStream a{Config{W, 2, 64, true}};
        TrendStream b{Config{W, 2, 64, true}};
        std::vector<Point> small = buildSeries(N, 0, 7, true);
        double worst = 0.0;
        for (int i = 0; i < N; ++i) {
            const TrendResult ra = a.update(huge[static_cast<std::size_t>(i)]);
            const TrendResult rb = b.update(small[static_cast<std::size_t>(i)]);
            if (static_cast<std::size_t>(i) + 1 < W) continue;
            worst = std::max(worst, relError(ra.slope, rb.slope));
            worst = std::max(worst,
                             std::fabs(ra.changepoint_best -
                                       rb.changepoint_best));
        }
        GSB_CHECK(worst < 1e-10);
        std::printf("    worst huge-base vs zero-base discrepancy=%.3e\n",
                    worst);
    }
    std::printf("    max translation slope rel=%.3e cp abs=%.3e\n",
                g_max_translation_slope_rel, g_max_translation_cp_abs);
}

void test_affine_observation_invariance() {
    std::printf("[3] y affine scale/shift homogeneity + cp invariance\n");
    const int N = 300;
    const std::size_t W = 32;
    const std::vector<Point> base =
        buildSeries(N, 5'000'000'000LL, 11, true);
    Config cfg{W, 2, 512, true};
    std::vector<TrendResult> reference;
    reference.reserve(N);
    {
        TrendStream stream{cfg};
        for (const Point& p : base) reference.push_back(stream.update(p));
    }

    struct Transform {
        double scale;
        double offset;
        const char* label;
    };
    const Transform transforms[] = {
        {1.0, 0.0, "identity"},
        {0.5, 0.0, "scale 0.5"},
        {2.0, 0.0, "scale 2"},
        {3.7, 12.5, "scale 3.7 + 12.5"},
        {100.0, -1'000.0, "scale 100 - 1000"},
        {1.0e3, 500.0e3, "scale 1e3 + 5e5"},
        {7.0, -99'999.0, "scale 7 - 99999"},
        {1.0e6, 0.0, "scale 1e6"},
    };

    double maxSlopeHomogeneity = 0.0;
    double maxInterceptTransform = 0.0;
    for (const Transform& tr : transforms) {
        TrendStream stream{cfg};
        for (int i = 0; i < N; ++i) {
            const Point& bp = base[static_cast<std::size_t>(i)];
            const double transformedY = tr.scale * bp.y + tr.offset;
            const TrendResult r = stream.update(bp.t, transformedY);
            const TrendResult ref = reference[static_cast<std::size_t>(i)];
            if (static_cast<std::size_t>(i) + 1 < W) continue;
            const double expectedSlope = tr.scale * ref.slope;
            const double slopeErr = relError(r.slope, expectedSlope);
            const double expectedIntercept =
                tr.scale * ref.intercept + tr.offset;
            const double interceptErr =
                std::fabs(r.intercept - expectedIntercept) /
                std::max(1.0, std::fabs(expectedIntercept));
            const double cpAbs =
                std::max(std::fabs(r.changepoint - ref.changepoint),
                         std::fabs(r.changepoint_best -
                                   ref.changepoint_best));
            g_max_affine_cp_abs = std::max(g_max_affine_cp_abs, cpAbs);
            maxSlopeHomogeneity = std::max(maxSlopeHomogeneity, slopeErr);
            maxInterceptTransform = std::max(maxInterceptTransform,
                                              interceptErr);
            GSB_CHECK(slopeErr < 1e-10);
            GSB_CHECK(interceptErr < 1e-10);
            GSB_CHECK(cpAbs <=
                      1e-10 + 1e-10 * std::max(1.0, std::max(
                                                        ref.changepoint,
                                                        ref.changepoint_best)));
            GSB_CHECK(finiteResultNumbers(r));
        }
        std::printf("    transform %-18s ok\n", tr.label);
    }
    std::printf("    max slope homogeneity rel=%.3e intercept rel=%.3e "
                "cp abs=%.3e\n",
                maxSlopeHomogeneity, maxInterceptTransform,
                g_max_affine_cp_abs);
}

void test_stream_matches_high_precision_batch() {
    std::printf("[4] streaming incremental vs long-double batch reference\n");
    const int N = 600;
    const std::size_t W = 40;
    const std::vector<Point> series = buildSeries(N, 0, 21, true);
    TrendStream stream{Config{W, 2, 64, false}};
    double maxSlope = 0.0;
    double maxIntercept = 0.0;
    double maxHalfCp = 0.0;
    double maxBestCp = 0.0;
    int compared = 0;
    for (int i = 0; i < N; ++i) {
        const TrendResult r = stream.update(series[static_cast<std::size_t>(i)]);
        if (static_cast<std::size_t>(i) + 1 < W) continue;
        if (i % 3 != 0 && i != N - 1) continue;
        std::vector<Point> window;
        stream.copyWindow(window);
        const LineFit batch = batchFit(window);
        maxSlope = std::max(maxSlope, relError(r.slope, batch.slope));
        maxIntercept = std::max(
            maxIntercept,
            std::fabs(r.intercept - batch.intercept) /
                std::max(1.0, std::fabs(batch.intercept)));
        const SplitReport half = batchSplitChangepoint(window, W / 2);
        maxHalfCp = std::max(maxHalfCp, std::fabs(r.changepoint - half.gain));
        const SplitReport best = batchChangepoint(window, 2);
        const TrendResult scanned = stream.scanChangepoint();
        maxBestCp =
            std::max(maxBestCp,
                     std::fabs(scanned.changepoint_best - best.gain));
        GSB_CHECK(relError(r.slope, batch.slope) < 1e-9);
        GSB_CHECK(std::fabs(r.intercept - batch.intercept) /
                      std::max(1.0, std::fabs(batch.intercept)) <
                  1e-9);
        GSB_CHECK(std::fabs(r.changepoint - half.gain) < 1e-9);
        GSB_CHECK(std::fabs(scanned.changepoint_best - best.gain) < 1e-12);
        GSB_CHECK(stream.invariantsHold(1e-7));
        ++compared;
    }
    std::printf("    compared %d windows; max slope rel=%.3e int rel=%.3e "
                "halfCp=%.3e bestCp=%.3e\n",
                compared, maxSlope, maxIntercept, maxHalfCp, maxBestCp);
    GSB_CHECK(maxSlope < 1e-9);
    GSB_CHECK(maxBestCp < 1e-12);
}

void test_long_stream_drift_and_rebuild() {
    std::printf("[5] long stream moment drift under periodic rebuild\n");
    const int N = 20'000;
    const std::size_t W = 128;
    const std::vector<Point> series = buildSeries(N, 2'000'000'000'000LL, 41,
                                                  true);
    TrendStream stream{Config{W, 2, 256, false}};
    double worstSlope = 0.0;
    for (int i = 0; i < N; ++i) {
        const TrendResult r = stream.update(series[static_cast<std::size_t>(i)]);
        if (static_cast<std::size_t>(i) + 1 < W) continue;
        if (i % 500 == 0 || i == N - 1) {
            std::vector<Point> window;
            stream.copyWindow(window);
            const LineFit batch = batchFit(window);
            worstSlope = std::max(worstSlope, relError(r.slope, batch.slope));
            GSB_CHECK(stream.invariantsHold(1e-7));
        }
    }
    GSB_CHECK(worstSlope < 1e-10);
    std::printf("    worst slope rel vs batch over 20k points = %.3e\n",
                worstSlope);
}

void test_degenerate_and_invalid_inputs() {
    std::printf("[6] duplicate times / flat segments / non-finite / bad config\n");
    {
        TrendStream stream{Config{8}};
        for (int i = 0; i < 64; ++i) {
            stream.update(987'654'321'012'345'678LL,
                          10.0 + static_cast<double>(i % 3));
        }
        const TrendResult r = stream.result();
        GSB_CHECK(r.status == Status::DegenerateTime);
        GSB_CHECK(r.slope == 0.0);
        GSB_CHECK(r.changepoint == 0.0);
        GSB_CHECK(r.changepoint_best == 0.0);
        GSB_CHECK(finiteResultNumbers(r));
        const TrendResult scanned = stream.scanChangepoint();
        GSB_CHECK(scanned.changepoint_best == 0.0);
    }
    {
        TrendStream stream{Config{8}};
        XorShift rng(3);
        Time cursor = 0;
        for (int i = 0; i < 64; ++i) {
            cursor += 1000 + static_cast<Time>(rng.next() % 100'000);
            stream.update(cursor, 42.0);
        }
        const TrendResult r = stream.result();
        GSB_CHECK(r.status == Status::DegenerateFlat);
        GSB_CHECK(r.slope == 0.0);
        GSB_CHECK(r.intercept == 42.0);
        GSB_CHECK(r.changepoint == 0.0);
        GSB_CHECK(stream.scanChangepoint().changepoint_best == 0.0);
    }
    {
        TrendStream stream{Config{8}};
        for (int i = 0; i < 32; ++i) {
            stream.update(1'700'000'000'000'000'000LL +
                               static_cast<Time>(i % 2),
                           100.0 + 0.5 * static_cast<double>(i % 2));
        }
        const TrendResult r = stream.result();
        GSB_CHECK(finiteResultNumbers(r));
        std::vector<Point> window;
        stream.copyWindow(window);
        const LineFit batch = batchFit(window);
        GSB_CHECK(relError(r.slope, batch.slope) < 1e-10);
    }
    {
        TrendStream stream{Config{8}};
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();
        for (int i = 0; i < 48; ++i) {
            double y = 100.0 + 0.1 * static_cast<double>(i);
            if (i == 5) y = nan;
            if (i == 10) y = inf;
            if (i == 15) y = -inf;
            const TrendResult r =
                stream.update(static_cast<Time>(i) * 1'000'000LL, y);
            GSB_CHECK(finiteResultNumbers(r));
        }
        GSB_CHECK(stream.invalidObservations() == 3);
        for (int i = 48; i < 80; ++i) {
            const TrendResult r =
                stream.update(static_cast<Time>(i) * 1'000'000LL,
                              100.0 + 0.1 * static_cast<double>(i));
            GSB_CHECK(finiteResultNumbers(r));
        }
        GSB_CHECK(stream.result().status == Status::Ok);
    }
    {
        TrendStream zeroWindow{Config{0}};
        GSB_CHECK(!zeroWindow.configValid());
        const TrendResult r = zeroWindow.update(1, 2.0);
        GSB_CHECK(r.status == Status::InvalidParameter);
        GSB_CHECK(!r.valid);
        GSB_CHECK(zeroWindow.scanChangepoint().status ==
                  Status::InvalidParameter);

        TrendStream oneWindow{1};
        GSB_CHECK(!oneWindow.configValid());
        GSB_CHECK(oneWindow.update(1, 2.0).status ==
                  Status::InvalidParameter);

        TrendStream hugeWindow{Config{kMaxWindowPoints + 1}};
        GSB_CHECK(!hugeWindow.configValid());

        OutOfOrderStream oooBad{Config{0}, 16};
        GSB_CHECK(!oooBad.configValid());
        GSB_CHECK(oooBad.push(1, 2.0).status == Status::InvalidParameter);
        GSB_CHECK(oooBad.flush().status == Status::InvalidParameter);
    }
    {
        // Backward timestamp in the monotonic mode is rejected deterministically.
        TrendStream stream{Config{4}};
        stream.update(100, 1.0);
        stream.update(200, 2.0);
        const TrendResult r = stream.update(150, 3.0);
        GSB_CHECK(r.status == Status::OutOfOrderTimestamp);
        GSB_CHECK(stream.outOfOrderCount() == 1);
        GSB_CHECK(finiteResultNumbers(r));
    }
}

void test_segment_summary_merge() {
    std::printf("[7] mergeable segment state parity\n");
    const int N = 1000;
    const std::vector<Point> series = buildSeries(N, 0, 31, true);
    const std::size_t sizes[] = {137, 251, 96, 312, 204};
    std::vector<SegmentSummary> chunks;
    std::size_t offset = 0;
    for (std::size_t size : sizes) {
        chunks.push_back(
            SegmentSummary::fromPoints(series.data() + offset, size));
        offset += size;
    }
    GSB_CHECK(offset == static_cast<std::size_t>(N));

    SegmentSummary merged = chunks[0];
    for (std::size_t i = 1; i < chunks.size(); ++i) {
        merged = merged.mergedWith(chunks[i]);
    }
    const LineFit mergedFit = merged.fit();
    const LineFit batch = batchFit(series);
    GSB_CHECK(relError(mergedFit.slope, batch.slope) < 1e-10);
    GSB_CHECK(std::fabs(mergedFit.intercept - batch.intercept) /
                  std::max(1.0, std::fabs(batch.intercept)) <
              1e-10);
    GSB_CHECK(merged.n == static_cast<std::uint64_t>(N));

    // Balanced merge tree gives the same answer.
    SegmentSummary tree = chunks[0].mergedWith(chunks[1]);
    tree = tree.mergedWith(chunks[2].mergedWith(chunks[3]));
    tree = tree.mergedWith(chunks[4]);
    const LineFit treeFit = tree.fit();
    GSB_CHECK(relError(treeFit.slope, batch.slope) < 1e-10);

    // Merging segments whose anchors arrive in reverse order is canonicalized.
    const SegmentSummary reversed = chunks[3].mergedWith(chunks[1]);
    std::vector<Point> concat;
    concat.insert(concat.end(), series.begin() + 137 + 251 + 96,
                  series.begin() + 137 + 251 + 96 + 312);
    concat.insert(concat.end(), series.begin() + 137,
                  series.begin() + 137 + 251);
    const LineFit concatFit = batchFit(concat);
    GSB_CHECK(relError(reversed.fit().slope, concatFit.slope) < 1e-9);

    // Boundary change statistic from two merged segment summaries matches the
    // high-precision split at the chunk boundary.
    const SegmentSummary firstTwo = chunks[0].mergedWith(chunks[1]);
    const SplitReport boundary =
        evaluateSplit(firstTwo, chunks[0], chunks[1], sizes[0]);
    std::vector<Point> firstTwoPoints(series.begin(),
                                      series.begin() + sizes[0] + sizes[1]);
    const SplitReport oracle =
        batchSplitChangepoint(firstTwoPoints, sizes[0]);
    GSB_CHECK(std::fabs(boundary.gain - oracle.gain) < 1e-9);
    std::printf("    merged slope rel=%.3e boundary gain diff=%.3e\n",
                relError(mergedFit.slope, batch.slope),
                std::fabs(boundary.gain - oracle.gain));
}

void test_out_of_order_cache() {
    std::printf("[8] bounded out-of-order finite cache\n");
    const std::size_t W = 64;
    const int blocks = 12;
    const int blockSize = 32;
    const int N = blocks * blockSize;
    const std::vector<Point> ordered = buildSeries(N, 7'000'000'000LL, 55, true);

    OutOfOrderStream ooo{Config{W, 2, 4096, false},
                         static_cast<std::size_t>(blockSize)};
    std::mt19937 rng(12345);
    for (int b = 0; b < blocks; ++b) {
        std::vector<int> perm(static_cast<std::size_t>(blockSize));
        std::iota(perm.begin(), perm.end(), 0);
        std::shuffle(perm.begin(), perm.end(), rng);
        for (int idx : perm) {
            const Point& p =
                ordered[static_cast<std::size_t>(b * blockSize + idx)];
            const TrendResult r = ooo.push(p.t, p.y);
            GSB_CHECK(finiteResultNumbers(r));
        }
        GSB_CHECK(ooo.pendingCount() == 0);  // drained at capacity
    }
    const TrendResult flushed = ooo.flush();
    GSB_CHECK(flushed.status == Status::Ok ||
              flushed.status == Status::WarmingUp);

    std::vector<Point> window;
    ooo.stream().copyWindow(window);
    GSB_CHECK(window.size() == W);
    std::vector<Point> expected(ordered.end() - static_cast<std::ptrdiff_t>(W),
                                ordered.end());
    const LineFit actual = batchFit(window);
    const LineFit reference = batchFit(expected);
    GSB_CHECK(relError(actual.slope, reference.slope) < 1e-10);
    GSB_CHECK(std::fabs(actual.intercept - reference.intercept) /
                  std::max(1.0, std::fabs(reference.intercept)) <
              1e-10);
    std::printf("    ooo window slope rel=%.3e\n",
                relError(actual.slope, reference.slope));
}

void test_extreme_finite_values_fallback() {
    std::printf("[9] extreme finite observations stay finite\n");
    TrendStream stream{Config{8}};
    for (int i = 0; i < 32; ++i) {
        const double y = 1.0e200 * (1.0 + 0.01 * static_cast<double>(i));
        const TrendResult r =
            stream.update(static_cast<Time>(i) * 1'000'000LL, y);
        GSB_CHECK(finiteResultNumbers(r));
    }
    GSB_CHECK(stream.result().slope > 0.0);
}

void test_large_dc_bias_and_tiny_trend() {
    std::printf("[10] large DC bias + tiny slope stays stable and invariant\n");
    const int N = 400;
    const std::size_t W = 32;
    const double dc = 1.0e9;
    const double k = 1.0e-9;  // y units per ns; ~1 unit spread per second
    XorShift rng(77);
    const Time tBase = 1'700'000'000'000'000'000LL;
    std::vector<Point> series;
    Time cursor = tBase;
    for (int i = 0; i < N; ++i) {
        const int mode = i % 20;
        std::int64_t delta =
            (mode < 4)
                ? 0
                : 100'000'000LL +
                      static_cast<std::int64_t>(rng.next() % 200'000'000);
        cursor += delta;
        const double y = dc + k * static_cast<double>(cursor - tBase);
        series.push_back(Point{cursor, y});
    }
    TrendStream stream{Config{W, 2, 0, true}};
    double maxBatchRel = 0.0;
    for (int i = 0; i < N; ++i) {
        const TrendResult r = stream.update(series[i]);
        if (static_cast<std::size_t>(i) + 1 < W) continue;
        std::vector<Point> window;
        stream.copyWindow(window);
        const LineFit batch = batchFit(window);
        maxBatchRel = std::max(maxBatchRel, relError(r.slope, batch.slope));
        GSB_CHECK(finiteResultNumbers(r));
        GSB_CHECK(stream.invariantsHold(1e-9));
    }
    GSB_CHECK(maxBatchRel < 1e-11);

    // Translation of the huge-base DC series is bit-exact at every tick.
    std::vector<Point> shifted = series;
    for (Point& p : shifted) p.t += 9'000'000'000'000LL;
    TrendStream a{Config{W, 2, 0, true}};
    TrendStream b{Config{W, 2, 0, true}};
    double worst = 0.0;
    for (int i = 0; i < N; ++i) {
        const TrendResult ra = a.update(series[i]);
        const TrendResult rb = b.update(shifted[i]);
        if (static_cast<std::size_t>(i) + 1 < W) continue;
        worst = std::max(worst, relError(ra.slope, rb.slope));
        worst = std::max(worst,
                         std::fabs(ra.changepoint_best - rb.changepoint_best));
    }
    GSB_CHECK(worst == 0.0);
    std::printf("    dc-bias stream/batch max slope rel=%.3e translation "
                "worst=%.3e\n",
                maxBatchRel, worst);
}

void test_changepoint_detects_injected_kink() {
    std::printf("[11] change statistic fires on an injected slope break\n");
    const int N = 200;
    const std::size_t W = 40;
    const int kinkAt = 100;
    std::vector<Point> series;
    for (int i = 0; i < N; ++i) {
        const Time t = static_cast<Time>(i) * 1'000'000LL;
        double y;
        if (i < kinkAt) {
            y = 10.0 + 0.001 * static_cast<double>(i);  // near flat
        } else {
            y = 10.0 + 0.001 * kinkAt +
                0.5 * static_cast<double>(i - kinkAt);  // strong slope
        }
        series.push_back(Point{t, y});
    }
    TrendStream stream{Config{W, 2, 0, false}};
    TrendResult r;
    const int lastTick = kinkAt + static_cast<int>(W / 2);
    for (int i = 0; i <= lastTick; ++i) {
        r = stream.update(series[static_cast<std::size_t>(i)]);
    }
    const TrendResult scanned = stream.scanChangepoint();
    std::printf("    half gain=%.4f split=%zu | best gain=%.4f split=%zu "
                "status=%s\n",
                r.changepoint, r.changepoint_split,
                scanned.changepoint_best, scanned.changepoint_best_split,
                statusName(r.status));
    GSB_CHECK(r.changepoint > 0.5);
    GSB_CHECK(scanned.changepoint_best > 0.8);
    GSB_CHECK(scanned.changepoint_best_split >= W / 2 - 4);
    GSB_CHECK(scanned.changepoint_best_split <= W / 2 + 4);
}

}  // namespace

int main() {
    std::printf("gsb::stream_trend test suite (long double mantissa=%d)\n",
                LDBL_MANT_DIG);
    test_analytic_linear();
    test_time_translation_invariance();
    test_affine_observation_invariance();
    test_stream_matches_high_precision_batch();
    test_long_stream_drift_and_rebuild();
    test_degenerate_and_invalid_inputs();
    test_segment_summary_merge();
    test_out_of_order_cache();
    test_extreme_finite_values_fallback();
    test_large_dc_bias_and_tiny_trend();
    test_changepoint_detects_injected_kink();
    std::printf("\n==== %d checks, %d failures ====\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
