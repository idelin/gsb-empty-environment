// gsb::stream_trend — embeddable, standard-library-only (C++17) variable-step
// streaming linear trend and online structural change-point statistics.
//
// Numerical design mapped to the four reported production faults:
//
//  1. Large nanosecond timestamps (e.g. 1.7e18) lose low bits when absolute
//     times are subtracted in double. Every time offset is an EXACT int64
//     integer subtraction against the segment/window time anchor and is only
//     converted to floating point afterwards. A constant translation of the
//     time axis yields identical integer offsets and bit-identical results.
//
//  2. Each SegmentSummary keeps a y anchor (the first observation of the
//     segment) and accumulates y moments in the centered coordinate
//     v = y - y_anchor. The subtraction of two nearby doubles is exact
//     (Sterbenz), so a large DC bias cannot cause cancellation. Regression is
//     affine covariant: slope(a*y+b) = a*slope(y); the primary change
//     statistic G = clamp((SSE0-SSEL-SSER)/SSE0,0,1) is a ratio of quantities
//     that all scale by a^2, hence invariant to positive scale and shift.
//
//  3. Duplicate timestamps, zero time span, constant (zero-variance) windows,
//     NaN/Inf observations and illegal configuration route to explicit Status
//     codes with finite deterministic payloads. The numeric path never divides
//     by a zero variance and bad input never terminates the host.
//
//  4. The sliding window uses two mergeable FIFO stacks holding
//     SegmentSummary aggregates (two-stack queue). Each point is moved O(1)
//     amortized; merges recenter newer segments with non-cancelling shifts;
//     no moment subtraction and no drift accumulation. Memory is O(window)
//     and per-update work is O(1) independent of total history. SegmentSummary
//     is also the public mergeable state for cross-segment state merging.
//
// Self contained: C++17 standard library only; no third-party dependencies.

#ifndef GSB_STREAM_TREND_HPP
#define GSB_STREAM_TREND_HPP

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace gsb {

using Time = std::int64_t;
using Real = double;

inline constexpr std::size_t kDefaultWindowPoints = 64;
inline constexpr std::size_t kDefaultMinSegmentPoints = 2;
inline constexpr std::size_t kMaxWindowPoints = 10'000'000;
inline constexpr int kVersionMajor = 3;
inline constexpr int kVersionMinor = 0;

// Deterministic machine-readable state of the latest update / result.
enum class Status : std::uint8_t {
    Ok = 0,                  // Enough points, non-degenerate fit and statistic.
    WarmingUp = 1,           // Window not yet full (partial-window result).
    InsufficientPoints = 2,  // Fewer than two valid points.
    DegenerateTime = 3,      // All timestamps coincide / zero time spread.
    DegenerateFlat = 4,      // Observations are constant (zero y variance).
    InvalidParameter = 5,    // Constructor configuration is illegal.
    InvalidObservation = 6,  // NaN/Inf observation rejected; last state held.
    OutOfOrderTimestamp = 7, // Backward timestamp fed to monotonic stream.
    NumericalRange = 8       // Finite but extreme values used scaled fallback.
};

inline const char* statusName(Status status) noexcept {
    switch (status) {
        case Status::Ok:                  return "Ok";
        case Status::WarmingUp:           return "WarmingUp";
        case Status::InsufficientPoints:  return "InsufficientPoints";
        case Status::DegenerateTime:      return "DegenerateTime";
        case Status::DegenerateFlat:      return "DegenerateFlat";
        case Status::InvalidParameter:    return "InvalidParameter";
        case Status::InvalidObservation:  return "InvalidObservation";
        case Status::OutOfOrderTimestamp: return "OutOfOrderTimestamp";
        case Status::NumericalRange:      return "NumericalRange";
    }
    return "Unknown";
}

// Configuration for TrendStream and batch helpers.
struct Config {
    std::size_t window_points = kDefaultWindowPoints;
    std::size_t min_segment_points = kDefaultMinSegmentPoints;
    // Retained for API compatibility; the merge-core engine is drift-free.
    std::size_t rebuild_every = 0;
    // When true, every update() additionally runs the O(W^2) stable scan.
    bool scan_on_update = false;
};

inline bool validConfig(const Config& cfg) noexcept {
    return cfg.window_points >= 2 && cfg.window_points <= kMaxWindowPoints;
}

inline Config normalizedConfig(Config cfg) noexcept {
    if (cfg.min_segment_points < 2) cfg.min_segment_points = 2;
    if (cfg.window_points >= 4 &&
        cfg.min_segment_points > cfg.window_points / 2) {
        cfg.min_segment_points = cfg.window_points / 2;
    }
    return cfg;
}

struct Point {
    Time t = 0;
    Real y = 0.0;
};

namespace detail {

inline bool finiteReal(Real value) noexcept { return std::isfinite(value); }

inline Real clamp01(Real value) noexcept {
    if (!(value > 0.0)) return 0.0;  // also maps NaN to 0
    if (value > 1.0) return 1.0;
    return value;
}

// Exact nonnegative difference hi - lo for hi >= lo as signed int64 values.
inline Real nonnegDeltaToDouble(Time hi, Time lo) noexcept {
    const std::uint64_t delta =
        static_cast<std::uint64_t>(hi) - static_cast<std::uint64_t>(lo);
    return static_cast<Real>(delta);
}

inline Real signedDeltaToDouble(Time a, Time b) noexcept {
    const long double delta =
        static_cast<long double>(a) - static_cast<long double>(b);
    return static_cast<Real>(delta);
}

// Time offset as long double derived from exact integer subtraction.
inline long double timeOffsetLD(Time t, Time anchor) noexcept {
    if (t >= anchor) {
        const std::uint64_t delta =
            static_cast<std::uint64_t>(t) -
            static_cast<std::uint64_t>(anchor);
        return static_cast<long double>(delta);
    }
    return static_cast<long double>(t) -
           static_cast<long double>(anchor);
}

inline Real ldToDouble(long double value) noexcept {
    if (!std::isfinite(value)) return 0.0;
    const long double maxReal =
        static_cast<long double>(std::numeric_limits<Real>::max());
    if (value > maxReal) return std::numeric_limits<Real>::max();
    if (value < -maxReal) return -std::numeric_limits<Real>::max();
    return static_cast<Real>(value);
}

}  // namespace detail

// OLS result. Coordinates are x = t - time_anchor and v = y - y_anchor; the
// fitted line is v = slope*x + intercept_v, and `intercept` is the fitted y
// value exactly at time_anchor (y_anchor + intercept_v).
struct LineFit {
    Real slope = 0.0;
    Real intercept = 0.0;   // fitted y at the segment time anchor
    Real mean_x = 0.0;
    Real mean_y = 0.0;       // arithmetic mean of raw y
    Real sse = 0.0;
    Real residual_rms = 0.0;
    Real r2 = 0.0;
    std::uint64_t n = 0;
    Status status = Status::WarmingUp;
    bool finite = false;
};

// Mergeable sufficient statistics in double-centered anchor coordinates:
//   x = t - time_anchor (integer-exact offset)
//   v = y - y_anchor    (DC-removed observation coordinate)
struct SegmentSummary {
    std::uint64_t n = 0;
    Time anchor = 0;       // time anchor (timestamp of the anchor sample)
    Real y_anchor = 0.0;   // observation anchor (y of the anchor sample)
    Time t_min = 0;
    Time t_max = 0;
    Real sx = 0.0;    // sum x
    Real sxx = 0.0;   // sum x^2
    Real sy = 0.0;    // sum v
    Real syy = 0.0;   // sum v^2
    Real sxy = 0.0;   // sum x*v
    Real y_min = std::numeric_limits<Real>::infinity();
    Real y_max = -std::numeric_limits<Real>::infinity();

    static SegmentSummary fromPoint(Time t, Real y) noexcept {
        SegmentSummary summary;
        summary.n = 1;
        summary.anchor = t;
        summary.y_anchor = y;
        summary.t_min = t;
        summary.t_max = t;
        summary.y_min = y;
        summary.y_max = y;
        // All centered moments of a single anchor point are zero.
        return summary;
    }

    static SegmentSummary fromPoints(const Point* points,
                                      std::size_t count) noexcept {
        SegmentSummary summary;
        if (count == 0 || points == nullptr) return summary;
        summary = fromPoint(points[0].t, points[0].y);
        for (std::size_t i = 1; i < count; ++i) {
            summary.addPoint(points[i].t, points[i].y);
        }
        return summary;
    }

    bool momentsFinite() const noexcept {
        return detail::finiteReal(sx) && detail::finiteReal(sxx) &&
               detail::finiteReal(sy) && detail::finiteReal(syy) &&
               detail::finiteReal(sxy) && detail::finiteReal(y_anchor);
    }

    // Add a contribution already expressed in the anchor coordinates (x, v).
    void addCentered(Real x, Real v) noexcept {
        ++n;
        sx += x;
        sxx = std::fma(x, x, sxx);
        sy += v;
        syy = std::fma(v, v, syy);
        sxy = std::fma(x, v, sxy);
    }

    // Compatibility alias for addCentered.
    void addXY(Real x, Real centeredY) noexcept { addCentered(x, centeredY); }

    // Remove a previously added centered contribution (advanced hosts).
    void removeXY(Real x, Real centeredY) noexcept {
        if (n == 0) return;
        --n;
        sx -= x;
        sxx -= x * x;
        sy -= centeredY;
        syy -= centeredY * centeredY;
        sxy -= x * centeredY;
    }

    // Add a raw timestamp/value; both offsets are anchored against this
    // summary's anchors. An empty summary adopts the point as its anchors.
    void addPoint(Time t, Real y) noexcept {
        if (n == 0) {
            *this = fromPoint(t, y);
            return;
        }
        // Ordered segments (the common case, anchor = oldest timestamp) use
        // exact integer subtraction so a huge absolute base cannot quantize
        // the offset; only genuinely backward samples use the signed helper.
        const Real x = (t >= anchor)
                           ? detail::nonnegDeltaToDouble(t, anchor)
                           : detail::signedDeltaToDouble(t, anchor);
        const Real v = y - y_anchor;  // exact for nearby doubles (Sterbenz)
        addCentered(x, v);
        if (t < t_min) t_min = t;
        if (t > t_max) t_max = t;
        if (y < y_min) y_min = y;
        if (y > y_max) y_max = y;
    }

    // Shift anchor coordinates: x' = x + dx, v' = v + dy. Positive shifts are
    // the merge path (newer segment onto the older anchor); the general formula
    // keeps the cross moment consistent.
    void shiftCoordinates(Real dx, Real dy) noexcept {
        if (n == 0 || (dx == 0.0 && dy == 0.0)) return;
        const Real countReal = static_cast<Real>(n);
        const Real oldSx = sx;
        const Real oldSy = sy;
        sxx += 2.0 * dx * oldSx + countReal * dx * dx;
        syy += 2.0 * dy * oldSy + countReal * dy * dy;
        sxy += dx * oldSy + dy * oldSx + countReal * dx * dy;
        sx += countReal * dx;
        sy += countReal * dy;
    }

    void shiftCoordinates(Real delta) noexcept {
        shiftCoordinates(delta, 0.0);
    }

    // Merge two summaries. The result time/y anchors come from the summary with
    // the earlier time anchor (the older contiguous segment); the other summary
    // is recentered by exact integer time gap and the y-anchor difference.
    SegmentSummary mergedWith(const SegmentSummary& other) const noexcept {
        if (n == 0) return other;
        if (other.n == 0) return *this;
        const bool thisIsOlder = anchor <= other.anchor;
        const Time mergedTimeAnchor =
            thisIsOlder ? anchor : other.anchor;
        const Real mergedYAnchor =
            thisIsOlder ? y_anchor : other.y_anchor;

        SegmentSummary left = *this;
        SegmentSummary right = other;
        left.shiftCoordinates(
            detail::nonnegDeltaToDouble(anchor, mergedTimeAnchor),
            y_anchor - mergedYAnchor);
        right.shiftCoordinates(
            detail::nonnegDeltaToDouble(other.anchor, mergedTimeAnchor),
            other.y_anchor - mergedYAnchor);

        left.n += other.n;
        left.anchor = mergedTimeAnchor;
        left.y_anchor = mergedYAnchor;
        left.t_min = std::min(t_min, other.t_min);
        left.t_max = std::max(t_max, other.t_max);
        left.sx += right.sx;
        left.sxx += right.sxx;
        left.sy += right.sy;
        left.syy += right.syy;
        left.sxy += right.sxy;
        left.y_min = std::min(y_min, other.y_min);
        left.y_max = std::max(y_max, other.y_max);
        return left;
    }

    // Stable OLS fit from the double-centered moments.
    LineFit fit() const noexcept {
        LineFit result;
        result.n = n;
        if (n == 0) {
            result.status = Status::WarmingUp;
            return result;
        }
        if (!momentsFinite()) {
            result.status = Status::NumericalRange;
            result.finite = false;
            return result;
        }
        const Real countReal = static_cast<Real>(n);
        const Real meanX = sx / countReal;
        const Real meanV = sy / countReal;
        result.mean_x = meanX;
        result.mean_y = y_anchor + meanV;

        const Real sxxCentered = std::fma(-sx, meanX, sxx);
        const Real sxyCentered = std::fma(-sx, meanV, sxy);
        const Real syyCentered = std::fma(-sy, meanV, syy);

        if (!(sxxCentered > 0.0) || !detail::finiteReal(sxxCentered)) {
            result.slope = 0.0;
            result.intercept = y_anchor + meanV;
            result.mean_y = y_anchor + meanV;
            result.r2 = 0.0;
            result.status = Status::DegenerateTime;
            result.finite = true;
            return result;
        }

        const Real slope = sxyCentered / sxxCentered;
        const Real interceptV = meanV - slope * meanX;
        const Real intercept = y_anchor + interceptV;
        Real sse = syyCentered - sxyCentered * slope;
        if (!detail::finiteReal(sse) || sse < 0.0) {
            const Real tolerance =
                1e-12 * std::max(1.0, std::abs(syyCentered));
            if (detail::finiteReal(syyCentered) && sse >= -tolerance) {
                sse = 0.0;
            } else {
                result.status = Status::NumericalRange;
                result.finite = false;
                result.slope = slope;
                result.intercept = intercept;
                return result;
            }
        }

        result.slope = slope;
        result.intercept = intercept;
        result.sse = sse;
        result.residual_rms = std::sqrt(sse / countReal);
        if (syyCentered > 0.0) {
            const Real r2 =
                (sxyCentered * sxyCentered) / (sxxCentered * syyCentered);
            result.r2 = detail::clamp01(r2);
        }
        result.status =
            (syyCentered <= 0.0) ? Status::DegenerateFlat : Status::Ok;
        result.finite = detail::finiteReal(slope) &&
                        detail::finiteReal(intercept) &&
                        detail::finiteReal(sse) &&
                        detail::finiteReal(result.residual_rms) &&
                        detail::finiteReal(result.r2);
        if (!result.finite) result.status = Status::NumericalRange;
        return result;
    }
};

// Full output of one streaming update / batch analysis. All numeric fields are
// finite for supported inputs; status explains degeneracies or rejection.
struct TrendResult {
    bool valid = false;
    Status status = Status::WarmingUp;
    std::size_t count = 0;
    std::uint64_t total_seen = 0;
    std::uint64_t invalid_observations = 0;
    std::uint64_t out_of_order_observations = 0;
    Time anchor_timestamp = 0;   // Oldest timestamp of the current window.
    Time last_timestamp = 0;
    Real span_ticks = 0.0;       // t_max - t_min via exact integer subtraction.
    Real mean_time_offset = 0.0; // Mean of (t - anchor).
    Real mean_y = 0.0;
    Real slope = 0.0;            // dy per integer time tick.
    Real intercept = 0.0;         // Fitted y at anchor_timestamp.
    Real r2 = 0.0;
    Real sse = 0.0;
    Real residual_rms = 0.0;
    // O(1) fixed-midpoint two-regime statistic, refreshed by every update().
    Real changepoint = 0.0;
    Real changepoint_f = 0.0;
    std::size_t changepoint_split = 0;
    // Stable best admissible split scan (scanChangepoint() or scan_on_update).
    Real changepoint_best = 0.0;
    Real changepoint_best_f = 0.0;
    std::size_t changepoint_best_split = 0;
};

// Normalized two-segment structural contrast at one split.
struct SplitReport {
    Real gain = 0.0;  // (SSE0 - SSEL - SSER) / SSE0, clamped to [0,1].
    Real f_stat = 0.0; // Chow-style F with 2 vs n-4 degrees of freedom.
    Real sse_all = 0.0;
    Real sse_parts = 0.0;
    std::size_t split = 0;
    Status status = Status::Ok;
};

inline SplitReport splitFromFits(const LineFit& fitAll,
                                const LineFit& fitLeft,
                                const LineFit& fitRight,
                                std::uint64_t totalCount,
                                std::size_t split_index) noexcept;

// Evaluate the normalized gain for a partition of `all` into `left`/`right`.
inline SplitReport evaluateSplit(const SegmentSummary& all,
                                 const SegmentSummary& left,
                                 const SegmentSummary& right,
                                 std::size_t split_index) noexcept {
    return splitFromFits(all.fit(), left.fit(), right.fit(),
                         all.n, split_index);
}

// Build the normalized two-regime contrast from already-computed fits (avoids
// refitting the window in the streaming hot path).
inline SplitReport splitFromFits(const LineFit& fitAll,
                                 const LineFit& fitLeft,
                                 const LineFit& fitRight,
                                 std::uint64_t totalCount,
                                 std::size_t split_index) noexcept {
    SplitReport report;
    report.split = split_index;
    report.sse_all = fitAll.sse;
    report.sse_parts = fitLeft.sse + fitRight.sse;
    if (!fitAll.finite || !fitLeft.finite || !fitRight.finite) {
        report.status = Status::NumericalRange;
        return report;
    }
    const Real sse0 = fitAll.sse;
    const Real sse1 = report.sse_parts;
    if (!(sse0 > 0.0) || !detail::finiteReal(sse0) ||
        !detail::finiteReal(sse1)) {
        report.status = Status::DegenerateFlat;
        return report;
    }
    report.gain = detail::clamp01((sse0 - sse1) / sse0);
    if (totalCount >= 5 && sse1 > 0.0 && detail::finiteReal(sse1)) {
        const Real fValue =
            ((sse0 - sse1) / 2.0) / (sse1 / static_cast<Real>(totalCount - 4));
        report.f_stat = detail::finiteReal(fValue) ? fValue : 0.0;
    }
    report.status = Status::Ok;
    return report;
}

namespace detail {

// Long-double sufficient moments in centered coordinates.
struct LdMoments {
    long double n = 0.0L;
    long double sx = 0.0L;
    long double sxx = 0.0L;
    long double sy = 0.0L;
    long double syy = 0.0L;
    long double sxy = 0.0L;

    void add(long double x, long double v) noexcept {
        n += 1.0L;
        sx += x;
        sxx += x * x;
        sy += v;
        syy += v * v;
        sxy += x * v;
    }
};

inline LineFit fitLongDouble(const LdMoments& moments,
                             Real yAnchor = 0.0) noexcept {
    LineFit fit;
    fit.n = static_cast<std::uint64_t>(moments.n);
    if (moments.n < 1.0L) {
        fit.status = Status::WarmingUp;
        return fit;
    }
    const long double n = moments.n;
    const long double meanX = moments.sx / n;
    const long double meanV = moments.sy / n;
    fit.mean_x = ldToDouble(meanX);
    fit.mean_y = ldToDouble((long double)yAnchor + meanV);

    const long double sxxC = moments.sxx - moments.sx * meanX;
    const long double sxyC = moments.sxy - moments.sx * meanV;
    const long double syyC = moments.syy - moments.sy * meanV;

    if (!(sxxC > 0.0L)) {
        fit.slope = 0.0;
        fit.intercept = ldToDouble((long double)yAnchor + meanV);
        fit.status = Status::DegenerateTime;
        fit.finite = true;
        return fit;
    }

    const long double slope = sxyC / sxxC;
    const long double interceptV = meanV - slope * meanX;
    long double sse = syyC - sxyC * slope;
    if (sse < 0.0L) sse = 0.0L;

    fit.slope = ldToDouble(slope);
    fit.intercept = ldToDouble((long double)yAnchor + interceptV);
    fit.sse = ldToDouble(sse);
    fit.residual_rms = ldToDouble(std::sqrt(sse / n));
    if (syyC > 0.0L) {
        long double r2 = sxyC * sxyC / (sxxC * syyC);
        if (r2 > 1.0L) r2 = 1.0L;
        if (r2 < 0.0L) r2 = 0.0L;
        fit.r2 = ldToDouble(r2);
    }
    fit.status = (syyC <= 0.0L) ? Status::DegenerateFlat : Status::Ok;
    fit.finite = std::isfinite(fit.slope) && std::isfinite(fit.intercept) &&
                 std::isfinite(fit.sse) && std::isfinite(fit.r2);
    return fit;
}

// Moments for [0,count) in the frame anchored at (tAnchor, yAnchor).
inline LdMoments momentsFrame(const Point* points, std::size_t count,
                               Time tAnchor, Real yAnchor) noexcept {
    LdMoments moments;
    for (std::size_t i = 0; i < count; ++i) {
        const long double x = timeOffsetLD(points[i].t, tAnchor);
        const long double v =
            static_cast<long double>(points[i].y) -
            static_cast<long double>(yAnchor);
        moments.add(x, v);
    }
    return moments;
}

// Stable O(W) best admissible split scan. Suffix summaries are built backwards
// with positive-shift merges, so every right segment is fit in its OWN local
// anchor frame (huge gaps / DC offsets cannot cause centered-sum cancellation).
// The forward left prefix stays in the window-front frame. Uses the same
// SegmentSummary/FMA numeric core as the O(1) streaming half statistic.
inline SplitReport scanSplitsStable(const Point* points, std::size_t count,
                                    std::size_t minSegment) {
    SplitReport best;
    if (points == nullptr || count < 2 || minSegment < 2 ||
        count < 2 * minSegment) {
        best.status = Status::InsufficientPoints;
        return best;
    }
    const SegmentSummary all = SegmentSummary::fromPoints(points, count);
    const LineFit fitAll = all.fit();
    best.sse_all = fitAll.sse;

    std::vector<SegmentSummary> suffix(count + 1);
    for (std::size_t k = count; k-- > 0;) {
        const SegmentSummary single =
            SegmentSummary::fromPoint(points[k].t, points[k].y);
        suffix[k] = single.mergedWith(suffix[k + 1]);
    }

    SegmentSummary left;
    Real bestGain = -1.0;
    for (std::size_t split = 1; split < count; ++split) {
        left = left.mergedWith(
            SegmentSummary::fromPoint(points[split - 1].t,
                                      points[split - 1].y));
        if (split < minSegment || count - split < minSegment) continue;
        const SplitReport report =
            evaluateSplit(all, left, suffix[split], split);
        if (report.gain > bestGain) {
            bestGain = report.gain;
            best = report;
        }
    }
    if (bestGain < 0.0) {
        best.status = Status::DegenerateFlat;
        best.gain = 0.0;
        best.split = 0;
    } else {
        best.status = Status::Ok;
    }
    return best;
}

}  // namespace detail

// High-precision batch OLS reference over a time-ordered point vector.
inline LineFit batchFit(const std::vector<Point>& points) {
    if (points.empty()) return LineFit{};
    const detail::LdMoments moments = detail::momentsFrame(
        points.data(), points.size(), points.front().t, points.front().y);
    return detail::fitLongDouble(moments, points.front().y);
}

// Stable best-split change statistic over the whole vector.
inline SplitReport batchChangepoint(const std::vector<Point>& points,
                                    std::size_t min_segment_points =
                                        kDefaultMinSegmentPoints) {
    return detail::scanSplitsStable(points.data(), points.size(),
                                    min_segment_points);
}

// Stable two-regime gain at one exact split k; each segment is fit in its own
// local anchor frame.
inline SplitReport batchSplitChangepoint(const std::vector<Point>& points,
                                         std::size_t k) {
    SplitReport report;
    report.split = k;
    const std::size_t n = points.size();
    if (k < 2 || n - k < 2 || n < 4) {
        report.status = Status::InsufficientPoints;
        return report;
    }
    const Time t0 = points.front().t;
    const Real y0 = points.front().y;
    const detail::LdMoments all =
        detail::momentsFrame(points.data(), n, t0, y0);
    const detail::LdMoments left =
        detail::momentsFrame(points.data(), k, t0, y0);
    const Time tk = points[k].t;
    const Real yk = points[k].y;
    const detail::LdMoments right =
        detail::momentsFrame(points.data() + k, n - k, tk, yk);
    const LineFit fitAll = detail::fitLongDouble(all, y0);
    const LineFit fitLeft = detail::fitLongDouble(left, y0);
    const LineFit fitRight = detail::fitLongDouble(right, yk);
    report.sse_all = fitAll.sse;
    report.sse_parts = fitLeft.sse + fitRight.sse;
    const Real sse0 = fitAll.sse;
    const Real sse1 = report.sse_parts;
    if (!(sse0 > 0.0)) {
        report.status = Status::DegenerateFlat;
        return report;
    }
    report.gain = detail::clamp01((sse0 - sse1) / sse0);
    if (n >= 5 && sse1 > 0.0) {
        const Real fValue =
            ((sse0 - sse1) / 2.0) / (sse1 / static_cast<Real>(n - 4));
        report.f_stat = detail::finiteReal(fValue) ? fValue : 0.0;
    }
    report.status = Status::Ok;
    return report;
}

// Batch convenience: stable trend + best-split statistic for a whole
// time-ordered segment, returned in the same TrendResult shape as the stream.
inline TrendResult batchAnalyze(const std::vector<Point>& points,
                                const Config& config = Config{}) {
    TrendResult result;
    result.count = points.size();
    result.total_seen = points.size();
    if (points.empty()) {
        result.status = Status::InsufficientPoints;
        return result;
    }
    result.valid = true;
    result.anchor_timestamp = points.front().t;
    result.last_timestamp = points.back().t;
    Time tMin = points.front().t;
    Time tMax = points.front().t;
    for (const Point& p : points) {
        tMin = std::min(tMin, p.t);
        tMax = std::max(tMax, p.t);
    }
    result.span_ticks = detail::nonnegDeltaToDouble(tMax, tMin);

    const LineFit fit = batchFit(points);
    result.slope = fit.slope;
    result.intercept = fit.intercept;
    result.mean_time_offset = fit.mean_x;
    result.mean_y = fit.mean_y;
    result.sse = fit.sse;
    result.residual_rms = fit.residual_rms;
    result.r2 = fit.r2;

    std::size_t minSegment = config.min_segment_points;
    if (minSegment < 2) minSegment = 2;
    if (points.size() >= 4 && minSegment > points.size() / 2) {
        minSegment = points.size() / 2;
    }
    const std::size_t half = points.size() / 2;
    if (points.size() >= 4 && half >= 2) {
        const SplitReport halfReport = batchSplitChangepoint(points, half);
        result.changepoint = halfReport.gain;
        result.changepoint_f = halfReport.f_stat;
        result.changepoint_split = half;
    }
    if (points.size() >= 2 * minSegment) {
        const SplitReport best = batchChangepoint(points, minSegment);
        result.changepoint_best = best.gain;
        result.changepoint_best_f = best.f_stat;
        result.changepoint_best_split = best.split;
    }
    result.status = fit.status;
    if (fit.status == Status::Ok && points.size() < config.window_points) {
        result.status = Status::WarmingUp;
    }
    return result;
}

// Fitted value of a TrendResult at an arbitrary integer timestamp.
inline Real predictAt(const TrendResult& result, Time timestamp) noexcept {
    const Real offset =
        detail::signedDeltaToDouble(timestamp, result.anchor_timestamp);
    return result.intercept + result.slope * offset;
}

namespace detail {

// FIFO queue whose top aggregate is a mergeable SegmentSummary. Two stacks:
// pushes append to `in` with a prefix aggregate; when the oldest element is
// needed and `out` is empty, all of `in` transfers to `out` building suffix
// aggregates. Each point moves O(1) amortized and no moment is subtracted.
class MergeQueue {
public:
    MergeQueue() = default;

    void clear() noexcept {
        in_.clear();
        out_.clear();
        size_ = 0;
    }

    std::size_t size() const noexcept { return size_; }

    void push(Point point) {
        ++size_;
        const SegmentSummary single =
            SegmentSummary::fromPoint(point.t, point.y);
        if (in_.empty()) {
            in_.push_back(Node{point, single});
        } else {
            in_.push_back(Node{point, in_.back().agg.mergedWith(single)});
        }
    }

    // Remove and return the oldest point (FIFO).
    Point popOldest() {
        if (out_.empty()) transfer();
        const Point oldest = out_.back().point;
        out_.pop_back();
        --size_;
        return oldest;
    }

    // Aggregate of the whole queue in its oldest-anchor coordinate frame.
    SegmentSummary summary() const {
        if (out_.empty()) {
            return in_.empty() ? SegmentSummary{} : in_.back().agg;
        }
        if (in_.empty()) return out_.back().agg;
        return out_.back().agg.mergedWith(in_.back().agg);
    }

    // Append points in logical oldest -> newest order.
    void copyOrdered(std::vector<Point>& output) const {
        for (auto it = out_.rbegin(); it != out_.rend(); ++it) {
            output.push_back(it->point);
        }
        for (const Node& node : in_) {
            output.push_back(node.point);
        }
    }

private:
    struct Node {
        Point point;
        SegmentSummary agg;
    };

    void transfer() {
        while (!in_.empty()) {
            const Point point = in_.back().point;
            in_.pop_back();
            const SegmentSummary single =
                SegmentSummary::fromPoint(point.t, point.y);
            if (out_.empty()) {
                out_.push_back(Node{point, single});
            } else {
                // `point` is older than every node currently in out_.
                out_.push_back(
                    Node{point, single.mergedWith(out_.back().agg)});
            }
        }
    }

    std::vector<Node> in_;
    std::vector<Node> out_;
    std::size_t size_ = 0;
};

}  // namespace detail

// Monotonic-timestamp streaming trend + change-point engine.
//
// Contract: timestamps fed to update() are non-decreasing (equal timestamps are
// allowed). For arbitrary arrival order use OutOfOrderStream (bounded finite
// reorder cache) or sort/batch first. Memory is O(window_points) and per-update
// cost is O(1), independent of total history length.
class TrendStream {
public:
    explicit TrendStream(Config config = Config{})
        : cfg_(normalizedConfig(config)) {
        config_ok_ = validConfig(cfg_);
        if (!config_ok_) return;
        min_segment_ = std::max<std::size_t>(2, cfg_.min_segment_points);
        left_cap_ = cfg_.window_points / 2;
        right_cap_ = cfg_.window_points - left_cap_;
        cp_enabled_ = cfg_.window_points >= 4 && left_cap_ >= min_segment_;
    }

    explicit TrendStream(std::size_t window_points)
        : TrendStream(Config{window_points}) {}

    TrendStream(const TrendStream&) = delete;
    TrendStream& operator=(const TrendStream&) = delete;
    TrendStream(TrendStream&&) noexcept = default;
    TrendStream& operator=(TrendStream&&) noexcept = default;

    bool configValid() const noexcept { return config_ok_; }
    const Config& config() const noexcept { return cfg_; }
    std::size_t windowSize() const noexcept { return cfg_.window_points; }
    std::size_t count() const noexcept { return count_; }
    std::uint64_t totalSeen() const noexcept { return total_seen_; }
    std::uint64_t invalidObservations() const noexcept {
        return invalid_count_;
    }
    std::uint64_t outOfOrderCount() const noexcept { return ooo_count_; }
    const TrendResult& result() const noexcept { return last_; }

    // Process one (timestamp, value) sample. Bad observation values never
    // corrupt state; the last valid result is held and rejection counted.
    TrendResult update(Time timestamp, Real value) {
        if (!config_ok_) {
            TrendResult degraded;
            degraded.valid = false;
            degraded.status = Status::InvalidParameter;
            return degraded;
        }
        if (!detail::finiteReal(value)) {
            ++invalid_count_;
            last_.invalid_observations = invalid_count_;
            TrendResult held = last_;
            held.status = Status::InvalidObservation;
            if (total_seen_ == 0) held.valid = false;
            return held;
        }
        if (has_last_time_ && timestamp < last_time_) {
            ++ooo_count_;
            last_.out_of_order_observations = ooo_count_;
            TrendResult held = last_;
            held.status = Status::OutOfOrderTimestamp;
            return held;
        }

        has_last_time_ = true;
        last_time_ = timestamp;
        ++total_seen_;

        // Route into the newer (right) half; overflow moves the oldest right
        // point into the left half; left overflow evicts the global oldest.
        right_.push(Point{timestamp, value});
        if (right_.size() > right_cap_) {
            const Point moved = right_.popOldest();
            left_.push(moved);
        }
        if (left_.size() > left_cap_) {
            left_.popOldest();
        }
        count_ = left_.size() + right_.size();

        last_ = buildResult();
        if (cfg_.scan_on_update) scanChangepoint();
        return last_;
    }

    TrendResult update(const Point& point) {
        return update(point.t, point.y);
    }

    // Stable O(W^2) best-admissible-split scan via the batch reference core.
    TrendResult scanChangepoint() {
        if (!config_ok_) {
            TrendResult degraded;
            degraded.status = Status::InvalidParameter;
            return degraded;
        }
        copyWindow(scan_points_);
        if (scan_points_.size() < 2 * min_segment_) {
            last_.changepoint_best = 0.0;
            last_.changepoint_best_f = 0.0;
            last_.changepoint_best_split = 0;
            return last_;
        }
        const SplitReport report =
            batchChangepoint(scan_points_, min_segment_);
        last_.changepoint_best = report.gain;
        last_.changepoint_best_f = report.f_stat;
        last_.changepoint_best_split = report.split;
        if (report.status == Status::NumericalRange) {
            last_.status = Status::NumericalRange;
        }
        return last_;
    }

    // Current window sufficient statistics, mergeable with other segments.
    SegmentSummary windowSummary() const {
        return left_.summary().mergedWith(right_.summary());
    }

    // Current window points in logical oldest -> newest order.
    void copyWindow(std::vector<Point>& output) const {
        output.clear();
        output.reserve(count_);
        left_.copyOrdered(output);
        right_.copyOrdered(output);
    }

    void clear() {
        left_.clear();
        right_.clear();
        scan_points_.clear();
        count_ = 0;
        total_seen_ = 0;
        invalid_count_ = 0;
        ooo_count_ = 0;
        has_last_time_ = false;
        last_time_ = 0;
        last_ = TrendResult{};
    }

    void reset(Config config) {
        cfg_ = normalizedConfig(config);
        config_ok_ = validConfig(cfg_);
        clear();
        if (!config_ok_) return;
        min_segment_ = std::max<std::size_t>(2, cfg_.min_segment_points);
        left_cap_ = cfg_.window_points / 2;
        right_cap_ = cfg_.window_points - left_cap_;
        cp_enabled_ = cfg_.window_points >= 4 && left_cap_ >= min_segment_;
    }

    void reset() { reset(cfg_); }

    // Test/debug helper: rebuild moments directly from the ordered window and
    // compare against the merge-queue aggregate.
    bool invariantsHold(Real tolerance = 1e-9) const {
        if (!config_ok_ || count_ == 0) return true;
        std::vector<Point> window;
        copyWindow(window);
        SegmentSummary expected =
            SegmentSummary::fromPoint(window.front().t, window.front().y);
        for (std::size_t i = 1; i < window.size(); ++i) {
            expected.addPoint(window[i].t, window[i].y);
        }
        const SegmentSummary actual = windowSummary();
        const Real scale = std::max({1.0, std::abs(expected.sx),
                                     std::abs(expected.sxx),
                                     std::abs(expected.sy),
                                     std::abs(expected.syy),
                                     std::abs(expected.sxy)});
        const Real tol = tolerance * scale;
        if (static_cast<std::uint64_t>(count_) != actual.n) return false;
        if (actual.anchor != expected.anchor) return false;
        if (std::abs(actual.y_anchor - expected.y_anchor) >
            1e-12 * std::max(1.0, std::abs(expected.y_anchor))) {
            return false;
        }
        if (std::abs(actual.sx - expected.sx) > tol) return false;
        if (std::abs(actual.sxx - expected.sxx) > tol) return false;
        if (std::abs(actual.sy - expected.sy) > tol) return false;
        if (std::abs(actual.syy - expected.syy) > tol) return false;
        if (std::abs(actual.sxy - expected.sxy) > tol) return false;
        return true;
    }

private:
    TrendResult buildResult() {
        TrendResult result;
        result.valid = true;
        result.count = count_;
        result.total_seen = total_seen_;
        result.invalid_observations = invalid_count_;
        result.out_of_order_observations = ooo_count_;
        result.last_timestamp = last_time_;

        const SegmentSummary left = left_.summary();
        const SegmentSummary right = right_.summary();
        const SegmentSummary full = left.mergedWith(right);
        result.anchor_timestamp = full.anchor;
        result.span_ticks =
            detail::nonnegDeltaToDouble(full.t_max, full.t_min);

        if (count_ == 0 || full.n == 0) {
            result.valid = false;
            result.status = Status::InsufficientPoints;
            return result;
        }

        const LineFit fit = full.fit();
        result.mean_time_offset = fit.mean_x;
        result.mean_y = fit.mean_y;

        // Defensive scaled fallback for finite but extreme observations whose
        // raw squared moments overflow double.
        if (!fit.finite) {
            std::vector<Point> window;
            copyWindow(window);
            const LineFit safeFit = batchFit(window);
            result.slope = safeFit.slope;
            result.intercept = safeFit.intercept;
            result.mean_time_offset = safeFit.mean_x;
            result.mean_y = safeFit.mean_y;
            result.sse = safeFit.sse;
            result.residual_rms = safeFit.residual_rms;
            result.r2 = safeFit.r2;
            fillHalfChangepoint(result, window);
            result.status = Status::NumericalRange;
            return result;
        }

        result.sse = fit.sse;
        result.residual_rms = fit.residual_rms;
        result.r2 = fit.r2;

        const bool exactFlat = full.y_min == full.y_max;

        if (count_ < 2) {
            result.slope = 0.0;
            result.intercept = full.y_anchor;
            result.status = Status::InsufficientPoints;
            return result;
        }

        if (result.span_ticks == 0.0 ||
            fit.status == Status::DegenerateTime) {
            result.slope = 0.0;
            result.intercept = fit.intercept;
            result.r2 = 0.0;
            result.changepoint = 0.0;
            result.changepoint_best = 0.0;
            result.status = Status::DegenerateTime;
            return result;
        }

        if (exactFlat || fit.status == Status::DegenerateFlat) {
            result.slope = 0.0;
            result.intercept = exactFlat ? full.y_min : fit.intercept;
            result.r2 = 0.0;
            result.sse = 0.0;
            result.residual_rms = 0.0;
            result.changepoint = 0.0;
            result.changepoint_f = 0.0;
            result.changepoint_best = 0.0;
            result.changepoint_best_f = 0.0;
            result.status = Status::DegenerateFlat;
            return result;
        }

        result.slope = fit.slope;
        result.intercept = fit.intercept;
        result.status =
            (count_ < cfg_.window_points) ? Status::WarmingUp : Status::Ok;

        if (cp_enabled_ && left.n >= min_segment_ &&
            right.n >= min_segment_) {
            const LineFit fitLeft = left.fit();
            const LineFit fitRight = right.fit();
            const SplitReport report = splitFromFits(
                fit, fitLeft, fitRight, full.n,
                static_cast<std::size_t>(left.n));
            result.changepoint = report.gain;
            result.changepoint_f = report.f_stat;
            result.changepoint_split = static_cast<std::size_t>(left.n);
            result.changepoint_best = report.gain;
            result.changepoint_best_f = report.f_stat;
            result.changepoint_best_split =
                static_cast<std::size_t>(left.n);
        }
        return result;
    }

    void fillHalfChangepoint(TrendResult& result,
                             const std::vector<Point>& window) const {
        const std::size_t n = window.size();
        if (n < 4) return;
        const std::size_t k = n / 2;
        if (k < 2 || n - k < 2) return;
        const SplitReport report = batchSplitChangepoint(window, k);
        result.changepoint = report.gain;
        result.changepoint_f = report.f_stat;
        result.changepoint_split = k;
        result.changepoint_best = report.gain;
        result.changepoint_best_f = report.f_stat;
        result.changepoint_best_split = k;
    }

    Config cfg_;
    bool config_ok_ = true;
    std::size_t min_segment_ = kDefaultMinSegmentPoints;
    std::size_t left_cap_ = kDefaultWindowPoints / 2;
    std::size_t right_cap_ = kDefaultWindowPoints - kDefaultWindowPoints / 2;
    bool cp_enabled_ = true;

    detail::MergeQueue left_;
    detail::MergeQueue right_;
    std::vector<Point> scan_points_;

    std::size_t count_ = 0;
    Time last_time_ = 0;
    bool has_last_time_ = false;

    std::uint64_t total_seen_ = 0;
    std::uint64_t invalid_count_ = 0;
    std::uint64_t ooo_count_ = 0;

    TrendResult last_;
};

// Bounded out-of-order arrival buffer. Points accumulate up to
// cache_capacity, then are deterministically sorted by (timestamp, arrival
// sequence) and released in order to a monotonic TrendStream. flush() releases
// the remainder. Memory stays bounded by cache plus downstream window.
class OutOfOrderStream {
public:
    OutOfOrderStream(Config config = Config{},
                     std::size_t cache_capacity = 0)
        : cfg_(config),
          capacity_(cache_capacity == 0
                        ? std::max<std::size_t>(256,
                                                config.window_points * 4)
                        : cache_capacity),
          stream_(config) {
        ok_ = stream_.configValid();
        if (!ok_) return;
        try {
            pending_.reserve(capacity_);
        } catch (...) {
            ok_ = false;
        }
    }

    bool configValid() const noexcept { return ok_; }
    std::size_t pendingCount() const noexcept { return pending_.size(); }
    const TrendStream& stream() const noexcept { return stream_; }
    const TrendResult& result() const noexcept { return last_; }

    TrendResult push(Time timestamp, Real value) {
        if (!ok_) {
            TrendResult degraded;
            degraded.status = Status::InvalidParameter;
            return degraded;
        }
        if (!detail::finiteReal(value)) {
            ++invalid_count_;
            TrendResult held = last_;
            held.status = Status::InvalidObservation;
            held.invalid_observations = invalid_count_;
            return held;
        }
        pending_.push_back(Pending{timestamp, value, sequence_++});
        if (pending_.size() >= capacity_) drain();
        return last_;
    }

    TrendResult flush() {
        if (!ok_) {
            TrendResult degraded;
            degraded.status = Status::InvalidParameter;
            return degraded;
        }
        if (!pending_.empty()) drain();
        return last_;
    }

    void reset() {
        pending_.clear();
        sequence_ = 0;
        invalid_count_ = 0;
        last_ = TrendResult{};
        stream_.reset(cfg_);
    }

private:
    struct Pending {
        Time t;
        Real y;
        std::uint64_t seq;
    };

    void drain() {
        std::sort(pending_.begin(), pending_.end(),
                  [](const Pending& a, const Pending& b) {
                      if (a.t != b.t) return a.t < b.t;
                      return a.seq < b.seq;
                  });
        for (const Pending& p : pending_) {
            last_ = stream_.update(p.t, p.y);
        }
        pending_.clear();
    }

    Config cfg_;
    std::size_t capacity_;
    bool ok_;
    std::uint64_t sequence_ = 0;
    std::uint64_t invalid_count_ = 0;
    std::vector<Pending> pending_;
    TrendStream stream_;
    TrendResult last_;
};

}  // namespace gsb

#endif  // GSB_STREAM_TREND_HPP
