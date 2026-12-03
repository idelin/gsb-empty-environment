package adaptiveplan

import "time"

// Config controls selectivity bucketing, stability thresholds, feedback
// retention and cache memory accounting.
type Config struct {
	// MaxMemoryBytes is the hard approximate LRU memory quota for all slots.
	MaxMemoryBytes int64

	// MaxPlanSlots is an additional LRU count bound.
	MaxPlanSlots int

	// LowSelectivityThreshold is the inclusive upper bound for BucketLow.
	LowSelectivityThreshold float64

	// HighSelectivityThreshold is the inclusive upper bound for BucketMedium.
	HighSelectivityThreshold float64

	// DeviationRatioThreshold triggers feedback instability when the symmetric
	// actual/estimated scan ratio exceeds it.
	DeviationRatioThreshold float64

	// SafeFallbackCostLimit is the cost ceiling above which a severely
	// mismatched execution is recorded as an invalidation generation.
	SafeFallbackCostLimit float64

	// MinFeedbackRuns is the minimum number of observations before feedback can
	// change a stability decision.
	MinFeedbackRuns int

	// FeedbackHistorySize bounds retained raw runtime samples per slot.
	FeedbackHistorySize int

	// SensitivityRatio marks a histogram as strongly skewed when its largest
	// and smallest representative selectivities differ by this factor.
	SensitivityRatio float64

	// DefaultTableRows is used only when neither statistics nor statement
	// metadata provide a table row count.
	DefaultTableRows int64

	// Now defaults to time.Now and is intended for deterministic tests.
	Now func() time.Time
}

// DefaultConfig returns production-oriented defaults.
func DefaultConfig() Config {
	return Config{
		MaxMemoryBytes:           4 << 20,
		MaxPlanSlots:             128,
		LowSelectivityThreshold:  0.02,
		HighSelectivityThreshold: 0.10,
		DeviationRatioThreshold:  2.0,
		SafeFallbackCostLimit:    5_000_000,
		MinFeedbackRuns:          1,
		FeedbackHistorySize:      16,
		SensitivityRatio:         10,
		DefaultTableRows:         100_000,
		Now:                      time.Now,
	}
}

func (c Config) withDefaults() Config {
	d := DefaultConfig()
	if c.MaxMemoryBytes <= 0 {
		c.MaxMemoryBytes = d.MaxMemoryBytes
	}
	if c.MaxPlanSlots <= 0 {
		c.MaxPlanSlots = d.MaxPlanSlots
	}
	if c.LowSelectivityThreshold <= 0 || c.LowSelectivityThreshold >= 1 {
		c.LowSelectivityThreshold = d.LowSelectivityThreshold
	}
	if c.HighSelectivityThreshold <= c.LowSelectivityThreshold || c.HighSelectivityThreshold >= 1 {
		c.HighSelectivityThreshold = d.HighSelectivityThreshold
	}
	if c.DeviationRatioThreshold <= 0 {
		c.DeviationRatioThreshold = d.DeviationRatioThreshold
	}
	if c.SafeFallbackCostLimit <= 0 {
		c.SafeFallbackCostLimit = d.SafeFallbackCostLimit
	}
	if c.MinFeedbackRuns < 0 {
		c.MinFeedbackRuns = d.MinFeedbackRuns
	}
	if c.FeedbackHistorySize <= 0 {
		c.FeedbackHistorySize = d.FeedbackHistorySize
	}
	if c.SensitivityRatio <= 1 {
		c.SensitivityRatio = d.SensitivityRatio
	}
	if c.DefaultTableRows <= 0 {
		c.DefaultTableRows = d.DefaultTableRows
	}
	if c.Now == nil {
		c.Now = d.Now
	}
	return c
}

// BucketForSelectivity maps a point selectivity to a routing bucket.
func (c Config) BucketForSelectivity(selectivity float64) SelectivityBucket {
	s := clampUnit(selectivity)
	if s <= c.LowSelectivityThreshold {
		return BucketLow
	}
	if s <= c.HighSelectivityThreshold {
		return BucketMedium
	}
	return BucketHigh
}

// BucketRange returns the conservative bucket for an interval and every bucket
// overlapped by the interval. The conservative choice avoids under-routing an
// uncertain parameter value to a cheap index plan.
func (c Config) BucketRange(r SelectivityRange) (SelectivityBucket, []SelectivityBucket) {
	r = NormalizeSelectivityRange(r.Point, r.Low, r.High)
	touched := make([]SelectivityBucket, 0, 3)

	if r.Low <= c.LowSelectivityThreshold {
		touched = append(touched, BucketLow)
	}
	if r.High > c.LowSelectivityThreshold && r.Low <= c.HighSelectivityThreshold {
		touched = append(touched, BucketMedium)
	}
	if r.High > c.HighSelectivityThreshold {
		touched = append(touched, BucketHigh)
	}
	if len(touched) == 0 {
		touched = append(touched, c.BucketForSelectivity(r.Point))
	}

	return c.BucketForSelectivity(r.High), touched
}

// SelectivityBucket identifies a plan class by estimated selectivity.
type SelectivityBucket string

const (
	// BucketLow is for highly selective predicates, typically index nested
	// loop or index seek plans.
	BucketLow SelectivityBucket = "low"

	// BucketMedium is for intermediate selectivity index scans.
	BucketMedium SelectivityBucket = "medium"

	// BucketHigh is for low-selectivity (large result) predicates, typically
	// hash join or full scan plans.
	BucketHigh SelectivityBucket = "high"
)

// NextBucket returns the next more conservative bucket.
func NextBucket(bucket SelectivityBucket) SelectivityBucket {
	switch bucket {
	case BucketLow:
		return BucketMedium
	case BucketMedium:
		return BucketHigh
	default:
		return BucketHigh
	}
}

func bucketRank(bucket SelectivityBucket) int {
	switch bucket {
	case BucketLow:
		return 0
	case BucketMedium:
		return 1
	default:
		return 2
	}
}
