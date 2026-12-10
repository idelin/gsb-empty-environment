// Minimal end-to-end demo for gsb::stream_trend.
// Build with the project (target gsb_demo) or directly:
//   clang++ -std=c++17 -O2 -Iinclude examples/demo.cpp -o demo && ./demo

#include "gsb/stream_trend.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace gsb;

int main() {
    // Irregular nanosecond telemetry: duplicate timestamps, a long silence,
    // a large epoch base and a slope break near i = 90.
    const Time base = 1'700'000'000'000'000'000LL;
    std::vector<Point> data;
    Time t = base;
    Time tBreak = base;
    for (int i = 0; i < 160; ++i) {
        if (i == 90) {
            t += 30'000'000'000LL;  // 30 s silence before the break
            tBreak = t;
        } else if (i % 7 != 0) {
            t += 2'000'000 + (i % 11) * 100'000;  // irregular 2..3 ms
        }
        // i % 7 == 0 (and i != 90) keeps the same timestamp: duplicate burst.
        double y = 420.0 + 1.0e-9 * static_cast<double>(t - base);
        y += 6.0 * std::sin(static_cast<double>(i) * 0.21);
        if (i >= 90) {
            y += 260.0 + 2.0e-7 * static_cast<double>(t - tBreak);
        }
        data.push_back(Point{t, y});
    }

    Config config;
    config.window_points = 40;
    config.scan_on_update = true;
    TrendStream stream(config);
    TrendResult last;
    for (const Point& p : data) last = stream.update(p);

    std::printf("final window: n=%zu status=%s\n", last.count,
                statusName(last.status));
    std::printf("  slope     = %.12g y/ns\n", last.slope);
    std::printf("  intercept = %.6f (fitted y at anchor %lld)\n",
                last.intercept,
                static_cast<long long>(last.anchor_timestamp));
    std::printf("  R^2       = %.6f\n", last.r2);
    std::printf("  half cp   = %.6f at split %zu (F=%.3f)\n",
                last.changepoint, last.changepoint_split,
                last.changepoint_f);
    std::printf("  best cp   = %.6f at split %zu\n",
                last.changepoint_best, last.changepoint_best_split);

    // (1) Time-axis translation invariance, compared tick by tick.
    TrendStream refTime(config);
    TrendStream movedTime(config);
    const Time shift = 12'345'678'901'234'567LL;
    double worstSlopeRel = 0.0;
    double worstCpAbs = 0.0;
    for (const Point& p : data) {
        const TrendResult r0 = refTime.update(p);
        const TrendResult r1 = movedTime.update(p.t + shift, p.y);
        if (r0.count == config.window_points) {
            worstSlopeRel = std::max(
                worstSlopeRel,
                std::fabs(r0.slope - r1.slope) /
                    std::max(1e-300, std::fabs(r0.slope)));
            worstCpAbs = std::max(
                worstCpAbs,
                std::fabs(r0.changepoint_best - r1.changepoint_best));
        }
    }
    std::printf("translation: max slope rel=%.3e max cp abs=%.3e\n",
                worstSlopeRel, worstCpAbs);

    // (2) Affine observation transform: slope homogeneous, cp unchanged.
    TrendStream refY(config);
    TrendStream affY(config);
    double maxCpDelta = 0.0;
    double maxSlopeHom = 0.0;
    const double scale = 2.5;
    const double offset = 9000.0;
    for (const Point& p : data) {
        const TrendResult r0 = refY.update(p);
        const TrendResult r1 = affY.update(p.t, scale * p.y + offset);
        if (r0.count == config.window_points) {
            maxCpDelta = std::max(
                maxCpDelta,
                std::fabs(r0.changepoint_best - r1.changepoint_best));
            maxSlopeHom = std::max(
                maxSlopeHom,
                std::fabs(r1.slope - scale * r0.slope) /
                    std::max(1e-300, std::fabs(scale * r0.slope)));
        }
    }
    std::printf("affine     : max cp abs delta=%.3e slope homogeneity rel="
                "%.3e\n",
                maxCpDelta, maxSlopeHom);

    // (3) Segment state merge against the high-precision batch reference.
    const std::size_t cut = 73;
    SegmentSummary first = SegmentSummary::fromPoints(data.data(), cut);
    SegmentSummary second =
        SegmentSummary::fromPoints(data.data() + cut, data.size() - cut);
    const SegmentSummary merged = first.mergedWith(second);
    const LineFit mergedFit = merged.fit();
    const LineFit batch = batchFit(data);
    std::printf("merge      : slope rel err vs batch=%.3e\n",
                std::fabs(mergedFit.slope - batch.slope) /
                    std::max(1e-300, std::fabs(batch.slope)));
    return 0;
}
