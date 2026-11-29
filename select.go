package promql

import "time"

// Engine holds evaluator-level settings. Its zero value uses Prometheus'
// default five-minute lookback delta.
type Engine struct {
	LookbackDelta time.Duration
}

// NewEngine returns an Engine configured with Prometheus' default lookback.
func NewEngine() *Engine {
	return &Engine{LookbackDelta: DefaultLookbackDelta}
}

func (e *Engine) effectiveLookback() time.Duration {
	if e == nil || e.LookbackDelta <= 0 {
		return DefaultLookbackDelta
	}
	return e.LookbackDelta
}

// InstantVector selects one instant-vector sample per matching series.
//
// For evaluation time t, the most recent non-stale-or-stale sample in
// (t-lookbackDelta, t] is selected. If that sample carries the staleness marker,
// the series is omitted. A normal NaN is retained as a value.
func (e *Engine) InstantVector(set Matrix, t int64, matchers ...Matcher) Vector {
	return SelectInstantVector(set, t, e.effectiveLookback(), matchers...)
}

// RangeVector selects range-vector samples for each matching series.
//
// The result contains every non-stale sample in (t-range, t]. Series with no
// samples in that interval are omitted.
func (e *Engine) RangeVector(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Matrix {
	return SelectRangeVector(set, t, rng, matchers...)
}

// SelectInstantVector applies Prometheus instant-vector lookback semantics.
func SelectInstantVector(set Matrix, t int64, lookback time.Duration, matchers ...Matcher) Vector {
	selector := Selector(matchers)
	out := make(Vector, 0, len(set))
	lookbackMS := lookback.Milliseconds()
	left := t - lookbackMS

	for _, series := range set {
		if !selector.Matches(series.Labels) {
			continue
		}
		point, ok := instantPoint(series.Samples, left, t)
		if !ok {
			continue
		}
		out = append(out, Sample{Metric: cloneLabels(series.Labels), T: point.T, V: point.V})
	}
	return sortedVector(out)
}

func instantPoint(points []SamplePoint, left, right int64) (SamplePoint, bool) {
	var latest SamplePoint
	found := false
	for _, point := range points {
		if point.T <= left || point.T > right {
			continue
		}
		if !found || point.T >= latest.T {
			latest = point
			found = true
		}
	}
	if !found || IsStaleNaN(latest.V) {
		return SamplePoint{}, false
	}
	return latest, true
}

// SelectRangeVector selects samples in (t-rng, t] and removes staleness
// markers. It does not apply the instant-vector lookback delta.
func SelectRangeVector(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Matrix {
	selector := Selector(matchers)
	left := t - rng.Milliseconds()
	out := make(Matrix, 0, len(set))

	for _, series := range set {
		if !selector.Matches(series.Labels) {
			continue
		}
		points := rangePoints(series.Samples, left, t)
		if len(points) == 0 {
			continue
		}
		out = append(out, Series{Labels: cloneLabels(series.Labels), Samples: points})
	}
	return sortedMatrix(out)
}

// RangePoints returns non-stale samples in (left, right], sorted by timestamp.
func RangePoints(points []SamplePoint, left, right int64) []SamplePoint {
	return rangePoints(points, left, right)
}

func rangePoints(points []SamplePoint, left, right int64) []SamplePoint {
	out := make([]SamplePoint, 0, len(points))
	for _, point := range points {
		if point.T <= left || point.T > right || IsStaleNaN(point.V) {
			continue
		}
		out = append(out, point)
	}
	sortPoints(out)
	return out
}

func sortPoints(points []SamplePoint) {
	// Keep this helper local to selection so callers do not pay for a copy when
	// their samples are already sorted.
	if len(points) < 2 {
		return
	}
	for i := 1; i < len(points); i++ {
		if points[i].T < points[i-1].T {
			copy(points, sortedPoints(points))
			return
		}
	}
}

// SelectInstantVectorSeries returns the selected point for one series.
func SelectInstantVectorSeries(series Series, t int64, lookback time.Duration) (SamplePoint, bool) {
	left := t - lookback.Milliseconds()
	return instantPoint(series.Samples, left, t)
}

// SelectRangeVectorSeries returns the selected points for one series.
func SelectRangeVectorSeries(series Series, t int64, rng time.Duration) []SamplePoint {
	left := t - rng.Milliseconds()
	return rangePoints(series.Samples, left, t)
}
