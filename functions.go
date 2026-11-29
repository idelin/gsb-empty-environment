package promql

import (
	"math"
	"time"
)

// ExtrapolatedRate implements the shared evaluator behind PromQL rate(),
// increase(), and delta().
//
// Timestamps and range bounds are Unix milliseconds. rangeStart and rangeEnd
// identify the evaluation window (rangeStart, rangeEnd]. Points outside the
// window and staleness markers are ignored. At least two remaining samples are
// required; otherwise ok is false.
//
// Counter reset correction, the 1.1x average-interval extrapolation threshold,
// and the counter zero-point truncation follow Prometheus' implementation.
func ExtrapolatedRate(points []SamplePoint, rangeStart, rangeEnd int64, isCounter, isRate bool) (value float64, ok bool) {
	samples := rangePoints(points, rangeStart, rangeEnd)
	if len(samples) < 2 {
		return 0, false
	}

	first := samples[0]
	last := samples[len(samples)-1]
	sampledIntervalMS := last.T - first.T
	if sampledIntervalMS <= 0 {
		return 0, false
	}
	sampledInterval := float64(sampledIntervalMS) / 1000
	numSamplesMinusOne := len(samples) - 1
	averageDurationBetweenSamples := sampledInterval / float64(numSamplesMinusOne)

	result := last.V - first.V
	if isCounter {
		prevValue := first.V
		for _, sample := range samples[1:] {
			if sample.V < prevValue {
				result += prevValue
			}
			prevValue = sample.V
		}
	}

	durationToStart := float64(first.T-rangeStart) / 1000
	durationToEnd := float64(rangeEnd-last.T) / 1000

	// If a boundary sample is more than 1.1 average intervals away from the
	// window edge, assume the series starts/ends inside the window and only
	// extrapolate half a sample interval toward that edge.
	extrapolationThreshold := averageDurationBetweenSamples * 1.1
	if durationToStart >= extrapolationThreshold {
		durationToStart = averageDurationBetweenSamples / 2
	}

	// Counters start at zero. Do not extrapolate a positive counter before the
	// point where its observed slope reaches zero.
	if isCounter && result > 0 && first.V >= 0 {
		durationToZero := sampledInterval * (first.V / result)
		if durationToZero < durationToStart {
			durationToStart = durationToZero
		}
	}

	if durationToEnd >= extrapolationThreshold {
		durationToEnd = averageDurationBetweenSamples / 2
	}

	extrapolateToInterval := sampledInterval + durationToStart + durationToEnd
	factor := extrapolateToInterval / sampledInterval
	if isRate {
		rangeSeconds := float64(rangeEnd-rangeStart) / 1000
		if rangeSeconds <= 0 {
			return 0, false
		}
		factor /= rangeSeconds
	}
	return result * factor, true
}

// Rate calculates a per-second counter rate over (rangeStart, rangeEnd].
func Rate(points []SamplePoint, rangeStart, rangeEnd int64) (float64, bool) {
	return ExtrapolatedRate(points, rangeStart, rangeEnd, true, true)
}

// Increase calculates counter increase over (rangeStart, rangeEnd].
func Increase(points []SamplePoint, rangeStart, rangeEnd int64) (float64, bool) {
	return ExtrapolatedRate(points, rangeStart, rangeEnd, true, false)
}

// Delta calculates a gauge's extrapolated change over (rangeStart, rangeEnd].
func Delta(points []SamplePoint, rangeStart, rangeEnd int64) (float64, bool) {
	return ExtrapolatedRate(points, rangeStart, rangeEnd, false, false)
}

// IRate calculates the per-second instantaneous slope from the final two
// distinct-timestamp samples in (rangeStart, rangeEnd]. It corrects a counter
// reset but does not extrapolate to range boundaries.
func IRate(points []SamplePoint, rangeStart, rangeEnd int64) (float64, bool) {
	return instantRate(points, rangeStart, rangeEnd, true)
}

// IDelta returns the difference between the final two distinct-timestamp
// samples in (rangeStart, rangeEnd]. It does not extrapolate or divide by time.
func IDelta(points []SamplePoint, rangeStart, rangeEnd int64) (float64, bool) {
	return instantRate(points, rangeStart, rangeEnd, false)
}

func instantRate(points []SamplePoint, rangeStart, rangeEnd int64, isRate bool) (float64, bool) {
	samples := rangePoints(points, rangeStart, rangeEnd)
	if len(samples) < 2 {
		return 0, false
	}

	last := samples[len(samples)-1]
	var previous SamplePoint
	foundPrevious := false
	for i := len(samples) - 2; i >= 0; i-- {
		if samples[i].T != last.T {
			previous = samples[i]
			foundPrevious = true
			break
		}
	}
	if !foundPrevious {
		return 0, false
	}

	result := last.V - previous.V
	if isRate && last.V < previous.V {
		// The counter reset during this interval; the increase is the new value
		// measured from zero.
		result = last.V
	}
	if !isRate {
		return result, true
	}

	interval := float64(last.T-previous.T) / 1000
	if interval <= 0 || math.IsNaN(interval) {
		return 0, false
	}
	return result / interval, true
}

// RangeFunction identifies a range-vector function.
type RangeFunction int

const (
	FunctionRate RangeFunction = iota
	FunctionIncrease
	FunctionDelta
	FunctionIRate
	FunctionIDelta
)

// ApplyRangeFunction evaluates fn for every matching series at time t over
// (t-rng, t]. Output samples carry the evaluation timestamp t.
func ApplyRangeFunction(set Matrix, t int64, rng time.Duration, fn RangeFunction, matchers ...Matcher) Vector {
	selector := Selector(matchers)
	rangeStart := t - rng.Milliseconds()
	out := make(Vector, 0, len(set))

	for _, series := range set {
		if !selector.Matches(series.Labels) {
			continue
		}
		var (
			value float64
			ok    bool
		)
		switch fn {
		case FunctionRate:
			value, ok = Rate(series.Samples, rangeStart, t)
		case FunctionIncrease:
			value, ok = Increase(series.Samples, rangeStart, t)
		case FunctionDelta:
			value, ok = Delta(series.Samples, rangeStart, t)
		case FunctionIRate:
			value, ok = IRate(series.Samples, rangeStart, t)
		case FunctionIDelta:
			value, ok = IDelta(series.Samples, rangeStart, t)
		}
		if !ok {
			continue
		}
		out = append(out, Sample{Metric: cloneLabels(series.Labels), T: t, V: value})
	}
	return sortedVector(out)
}

// RateVector evaluates rate() for every matching series.
func RateVector(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Vector {
	return ApplyRangeFunction(set, t, rng, FunctionRate, matchers...)
}

// IncreaseVector evaluates increase() for every matching series.
func IncreaseVector(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Vector {
	return ApplyRangeFunction(set, t, rng, FunctionIncrease, matchers...)
}

// DeltaVector evaluates delta() for every matching series.
func DeltaVector(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Vector {
	return ApplyRangeFunction(set, t, rng, FunctionDelta, matchers...)
}

// IRateVector evaluates irate() for every matching series.
func IRateVector(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Vector {
	return ApplyRangeFunction(set, t, rng, FunctionIRate, matchers...)
}

// IDeltaVector evaluates idelta() for every matching series.
func IDeltaVector(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Vector {
	return ApplyRangeFunction(set, t, rng, FunctionIDelta, matchers...)
}

// RateSeries evaluates rate() for one series.
func RateSeries(series Series, t int64, rng time.Duration) (float64, bool) {
	return Rate(series.Samples, t-rng.Milliseconds(), t)
}

// IncreaseSeries evaluates increase() for one series.
func IncreaseSeries(series Series, t int64, rng time.Duration) (float64, bool) {
	return Increase(series.Samples, t-rng.Milliseconds(), t)
}

// DeltaSeries evaluates delta() for one series.
func DeltaSeries(series Series, t int64, rng time.Duration) (float64, bool) {
	return Delta(series.Samples, t-rng.Milliseconds(), t)
}

// IRateSeries evaluates irate() for one series.
func IRateSeries(series Series, t int64, rng time.Duration) (float64, bool) {
	return IRate(series.Samples, t-rng.Milliseconds(), t)
}

// IDeltaSeries evaluates idelta() for one series.
func IDeltaSeries(series Series, t int64, rng time.Duration) (float64, bool) {
	return IDelta(series.Samples, t-rng.Milliseconds(), t)
}

// Engine convenience methods.

func (e *Engine) Rate(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Vector {
	return RateVector(set, t, rng, matchers...)
}

func (e *Engine) Increase(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Vector {
	return IncreaseVector(set, t, rng, matchers...)
}

func (e *Engine) Delta(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Vector {
	return DeltaVector(set, t, rng, matchers...)
}

func (e *Engine) IRate(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Vector {
	return IRateVector(set, t, rng, matchers...)
}

func (e *Engine) IDelta(set Matrix, t int64, rng time.Duration, matchers ...Matcher) Vector {
	return IDeltaVector(set, t, rng, matchers...)
}
