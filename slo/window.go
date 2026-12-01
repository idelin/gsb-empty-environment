package slo

import "time"

// WindowResult is the precise evaluation of one rolling window at one
// query instant.
type WindowResult struct {
	// Window is the configured window duration.
	Window time.Duration
	// Start/End are the half-open query interval [Start, End).
	Start time.Time
	End   time.Time
	// Buckets is the number of minute buckets that contributed.
	Buckets int
	// Total/Good/Errors are aggregated event counters.
	Total  int64
	Good   int64
	Errors int64
	// HasTraffic is false when Total == 0. All rates are then zero so
	// callers never observe NaN from denominator protection.
	HasTraffic bool
	// ErrorRate is Errors/Total, or 0 for zero-traffic windows.
	ErrorRate float64
	// BurnRate is ErrorRate/(1-SLO target), or 0 for zero-traffic or
	// invalid targets. A burn rate of 1 means the error budget is being
	// consumed exactly at the SLO-allowed rate.
	BurnRate float64
}

// ErrorRateFor returns errors/total with zero-denominator protection.
func ErrorRateFor(total, errors int64) float64 {
	if total <= 0 {
		return 0
	}
	return float64(errors) / float64(total)
}

// BurnRateFor converts an error rate into a burn rate against the SLO
// target: burn_rate = error_rate / (1 - slo_target). A target at or above
// 1 has no positive error budget and yields 0; Rule.Validate rejects such
// configurations before evaluation.
func BurnRateFor(errorRate, target float64) float64 {
	budget := 1 - target
	if budget <= 0 {
		return 0
	}
	return errorRate / budget
}

// EvaluateWindow aggregates the store over window ending at now and
// computes the error rate and burn rate against target.
func EvaluateWindow(store *Store, now time.Time, window time.Duration, target float64) WindowResult {
	counts := store.WindowCounts(now, window)
	result := WindowResult{
		Window:  window,
		Start:   counts.Start,
		End:     counts.End,
		Buckets: counts.Buckets,
		Total:   counts.Total,
		Good:    counts.Good,
	}
	result.Errors = counts.Total - counts.Good
	if counts.Total > 0 {
		result.HasTraffic = true
		result.ErrorRate = ErrorRateFor(counts.Total, result.Errors)
		result.BurnRate = BurnRateFor(result.ErrorRate, target)
	}
	return result
}
