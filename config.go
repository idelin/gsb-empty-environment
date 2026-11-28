package zero3

// Config controls the parameter lifecycle and gradient reducer.
//
// Zero values are deliberately useful: one data-parallel rank, no prefetch,
// one gradient-accumulation step, and a single unbounded reduce bucket.
type Config struct {
	// DataParallelSize is the number of ranks in the ZeRO data-parallel
	// group.  DP is an accepted spelling of the same field.
	DataParallelSize int
	DP               int

	// Rank is the local rank.  Engine constructors also accept an explicit
	// rank through NewWithRank.
	Rank int

	// MaxLiveParameters is the strict budget for full-parameter elements
	// resident at one time.  MaxLiveParamElements is an alias.  Zero means
	// unbounded.
	MaxLiveParameters    int
	MaxLiveParamElements int

	// MaxLiveParamCount optionally limits the number of full parameters
	// resident at once.  Zero means unbounded.  It is independent of the
	// element budget.
	MaxLiveParamCount int

	// MaxReuseDistance is the scheduler distance within which an idle full
	// parameter may be kept for reuse.  A non-positive value releases idle
	// parameters as soon as their hooks finish (unless prefetched or active).
	MaxReuseDistance int

	// PrefetchBucketSize is the maximum number of distinct parameters
	// prefetched ahead of the current layer.  PrefetchBucketElements provides
	// an element-based alternative.  Either may be zero to disable prefetch.
	PrefetchBucketSize     int
	PrefetchBucketElements int

	// GradAccumSteps is the number of micro-steps in one optimizer step.
	// A value <= 1 means every micro-step is final.
	GradAccumSteps int

	// OverlapComm allows a full reduce bucket to start ReduceScatter while
	// the backward pass continues.  The step-end barrier still waits for all
	// outstanding reductions.
	OverlapComm bool

	// ReduceBucketElements is the target capacity of a contiguous gradient
	// bucket.  ReduceBucketSize is an alias.  Zero creates one bucket that is
	// flushed at step end.
	ReduceBucketElements int
	ReduceBucketSize     int

	// AsyncReduce controls whether overlap_comm reductions use a background
	// worker.  When false, overlap_comm reductions are performed eagerly but
	// synchronously at the bucket boundary.
	AsyncReduce bool

	// AllowGradientWithoutLiveParameter relaxes the default check that a
	// parameter must be AVAILABLE when its gradient is submitted.  It is
	// useful for pure bucketing tests.  Hooks never need this relaxation.
	AllowGradientWithoutLiveParameter bool
}

// Normalized returns a copy with aliases and defaults resolved.
func (c Config) Normalized() Config {
	out := c

	if out.DataParallelSize <= 0 {
		out.DataParallelSize = out.DP
	}
	if out.DataParallelSize <= 0 {
		out.DataParallelSize = 1
	}
	if out.DP <= 0 {
		out.DP = out.DataParallelSize
	}

	if out.MaxLiveParamElements <= 0 {
		out.MaxLiveParamElements = out.MaxLiveParameters
	}
	if out.MaxLiveParamElements < 0 {
		out.MaxLiveParamElements = 0
	}
	if out.MaxLiveParameters < 0 {
		out.MaxLiveParameters = 0
	}
	if out.MaxLiveParamCount < 0 {
		out.MaxLiveParamCount = 0
	}

	if out.PrefetchBucketElements < 0 {
		out.PrefetchBucketElements = 0
	}
	if out.PrefetchBucketSize < 0 {
		out.PrefetchBucketSize = 0
	}

	if out.GradAccumSteps <= 0 {
		out.GradAccumSteps = 1
	}

	if out.ReduceBucketElements <= 0 {
		out.ReduceBucketElements = out.ReduceBucketSize
	}
	if out.ReduceBucketElements < 0 {
		out.ReduceBucketElements = 0
	}
	if out.ReduceBucketSize < 0 {
		out.ReduceBucketSize = 0
	}

	return out
}

func (c Config) liveElementLimit() int {
	if c.MaxLiveParamElements > 0 {
		return c.MaxLiveParamElements
	}
	return 0
}

func (c Config) bucketCapacity() int {
	if c.ReduceBucketElements > 0 {
		return c.ReduceBucketElements
	}
	return int(^uint(0) >> 1)
}
