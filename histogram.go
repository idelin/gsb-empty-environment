package exponentialhistogram

import (
	"fmt"
	"math"
)

// Config controls an exponential histogram.
//
// Zero values are interpreted as defaults by NewWithConfig. Use the option
// constructors when an explicit zero is required (for example, MaxScale 0).
type Config struct {
	// MaxSize is the maximum number of buckets in each of the positive and
	// negative ranges. The default is 160.
	MaxSize int

	// MaxScale is the initial (highest precision) scale. The default is 20.
	MaxScale int

	// MinScale is the lowest scale automatic downsampling may reach. The
	// default is -10.
	MinScale int

	// ZeroThreshold is the inclusive absolute-value dead zone mapped into the
	// zero bucket. The default is 0.
	ZeroThreshold float64
}

// DefaultConfig returns the OpenTelemetry default configuration.
func DefaultConfig() Config {
	return Config{
		MaxSize:       DefaultMaxSize,
		MaxScale:      DefaultMaxScale,
		MinScale:      DefaultMinScale,
		ZeroThreshold: 0,
	}
}

// Option customizes a histogram configuration.
type Option func(*Config)

// WithMaxSize sets the maximum number of buckets per sign.
func WithMaxSize(maxSize int) Option {
	return func(cfg *Config) {
		cfg.MaxSize = maxSize
	}
}

// WithMaxScale sets the initial and highest permitted scale.
func WithMaxScale(maxScale int) Option {
	return func(cfg *Config) {
		cfg.MaxScale = maxScale
	}
}

// WithMinScale sets the lowest scale automatic downsampling may reach.
func WithMinScale(minScale int) Option {
	return func(cfg *Config) {
		cfg.MinScale = minScale
	}
}

// WithZeroThreshold sets the inclusive absolute-value zero dead zone.
func WithZeroThreshold(threshold float64) Option {
	return func(cfg *Config) {
		cfg.ZeroThreshold = threshold
	}
}

// Histogram is an OpenTelemetry native exponential histogram. Positive,
// negative, and zero observations are kept in independent counters.
//
// A Histogram is safe for use as a mutable aggregation value. Concurrent
// mutation and reads require external synchronization.
type Histogram struct {
	maxSize       int
	maxScale      int
	minScale      int
	scale         int
	zeroThreshold float64

	positive bucketRing
	negative bucketRing

	zeroCount uint64
	count     uint64
	sum       float64
	min       float64
	max       float64
	hasValues bool
}

// New creates a histogram using the default configuration and applies opts.
func New(opts ...Option) (*Histogram, error) {
	cfg := DefaultConfig()
	for _, opt := range opts {
		if opt != nil {
			opt(&cfg)
		}
	}
	return newHistogram(cfg)
}

// NewWithConfig creates a histogram from cfg. Zero-valued configuration fields
// select their documented defaults.
func NewWithConfig(cfg Config) (*Histogram, error) {
	return newHistogram(cfg.withDefaults())
}

// NewDefault creates a histogram with the OpenTelemetry defaults.
func NewDefault() *Histogram {
	histogram, err := newHistogram(DefaultConfig())
	if err != nil {
		panic(err)
	}
	return histogram
}

func (cfg Config) withDefaults() Config {
	if cfg.MaxSize == 0 {
		cfg.MaxSize = DefaultMaxSize
	}
	if cfg.MaxScale == 0 {
		cfg.MaxScale = DefaultMaxScale
	}
	if cfg.MinScale == 0 {
		cfg.MinScale = DefaultMinScale
	}
	return cfg
}

func (cfg Config) validate() error {
	if cfg.MaxSize < 1 {
		return fmt.Errorf("%w: MaxSize must be positive", ErrInvalidConfig)
	}
	if cfg.MaxScale < MinMappingScale || cfg.MaxScale > MaxMappingScale {
		return fmt.Errorf("%w: MaxScale %d outside [%d, %d]", ErrInvalidConfig, cfg.MaxScale, MinMappingScale, MaxMappingScale)
	}
	if cfg.MinScale < MinMappingScale || cfg.MinScale > cfg.MaxScale {
		return fmt.Errorf("%w: MinScale %d must be in [%d, MaxScale]", ErrInvalidConfig, cfg.MinScale, MinMappingScale)
	}
	if cfg.ZeroThreshold < 0 || math.IsNaN(cfg.ZeroThreshold) || math.IsInf(cfg.ZeroThreshold, 0) {
		return fmt.Errorf("%w: ZeroThreshold must be finite and non-negative", ErrInvalidConfig)
	}
	return nil
}

func newHistogram(cfg Config) (*Histogram, error) {
	if err := cfg.validate(); err != nil {
		return nil, err
	}
	return &Histogram{
		maxSize:       cfg.MaxSize,
		maxScale:      cfg.MaxScale,
		minScale:      cfg.MinScale,
		scale:         cfg.MaxScale,
		zeroThreshold: cfg.ZeroThreshold,
	}, nil
}

// Record adds one observation.
func (h *Histogram) Record(value float64) error {
	return h.RecordN(value, 1)
}

// RecordN adds n identical observations. A zero count is a no-op.
func (h *Histogram) RecordN(value float64, n uint64) error {
	if n == 0 {
		if math.IsNaN(value) || math.IsInf(value, 0) {
			return ErrNonFinite
		}
		return nil
	}
	if math.IsNaN(value) || math.IsInf(value, 0) {
		return ErrNonFinite
	}

	absolute := math.Abs(value)
	if absolute <= h.zeroThreshold {
		h.zeroCount += n
	} else {
		ring := &h.positive
		if value < 0 {
			ring = &h.negative
		}

		for {
			index, err := MapToIndex(absolute, h.scale)
			if err != nil {
				return err
			}
			other := &h.negative
			if ring == &h.negative {
				other = &h.positive
			}
			if ring.spanWith(index) <= h.maxSize && other.length <= h.maxSize {
				ring.add(index, n)
				break
			}
			if !h.downscaleOne() {
				return ErrMaxSizeExceeded
			}
		}
	}

	h.count += n
	h.sum += value * float64(n)
	if !h.hasValues {
		h.min = value
		h.max = value
		h.hasValues = true
	} else {
		if value < h.min {
			h.min = value
		}
		if value > h.max {
			h.max = value
		}
	}
	return nil
}

// Merge merges other into h without mutating other. Both histograms are first
// reduced to the lower of their scales, their zero thresholds are unified to
// the larger threshold, and the result is downsampled until both bucket ranges
// fit the smaller MaxSize.
func (h *Histogram) Merge(other *Histogram) error {
	if other == nil {
		return fmt.Errorf("%w: nil histogram", ErrInvalidConfig)
	}
	if h == other {
		other = other.Clone()
	}
	merged, err := mergeHistograms(h, other)
	if err != nil {
		return err
	}
	*h = *merged
	return nil
}

// Clone returns a deep copy of h.
func (h *Histogram) Clone() *Histogram {
	clone := *h
	clone.positive = h.positive.clone()
	clone.negative = h.negative.clone()
	return &clone
}

// Scale returns the current scale.
func (h *Histogram) Scale() int {
	return h.scale
}

// MaxSize returns the per-side bucket limit.
func (h *Histogram) MaxSize() int {
	return h.maxSize
}

// MaxScale returns the configured maximum scale.
func (h *Histogram) MaxScale() int {
	return h.maxScale
}

// MinScale returns the configured minimum scale.
func (h *Histogram) MinScale() int {
	return h.minScale
}

// Config returns the effective histogram configuration.
func (h *Histogram) Config() Config {
	return Config{
		MaxSize:       h.maxSize,
		MaxScale:      h.maxScale,
		MinScale:      h.minScale,
		ZeroThreshold: h.zeroThreshold,
	}
}

// ZeroThreshold returns the inclusive zero dead zone.
func (h *Histogram) ZeroThreshold() float64 {
	return h.zeroThreshold
}

// Count returns the number of recorded finite observations.
func (h *Histogram) Count() uint64 {
	return h.count
}

// Sum returns the arithmetic sum of all recorded observations.
func (h *Histogram) Sum() float64 {
	return h.sum
}

// Min returns the exact minimum observation, if any.
func (h *Histogram) Min() (float64, bool) {
	return h.min, h.hasValues
}

// Max returns the exact maximum observation, if any.
func (h *Histogram) Max() (float64, bool) {
	return h.max, h.hasValues
}

// ZeroCount returns the number of observations in the zero bucket.
func (h *Histogram) ZeroCount() uint64 {
	return h.zeroCount
}

// Reset clears all observations and restores the initial maximum scale while
// retaining the configured limits and zero threshold.
func (h *Histogram) Reset() {
	h.scale = h.maxScale
	h.positive = bucketRing{}
	h.negative = bucketRing{}
	h.zeroCount = 0
	h.count = 0
	h.sum = 0
	h.min = 0
	h.max = 0
	h.hasValues = false
}

// Bucket is one populated position in an exponential bucket range.
type Bucket struct {
	Index int
	Count uint64
}

// Buckets is the OTLP-compatible dense bucket representation. Offset is the
// index of Counts[0].
type Buckets struct {
	Offset int
	Counts []uint64
}

// Len returns the number of bucket positions, including internal zeros.
func (b Buckets) Len() int {
	return len(b.Counts)
}

// Total returns the sum of all bucket counts.
func (b Buckets) Total() uint64 {
	var total uint64
	for _, count := range b.Counts {
		total += count
	}
	return total
}

func bucketsOf(ring *bucketRing) Buckets {
	if ring.empty() {
		return Buckets{}
	}
	counts := make([]uint64, ring.length)
	for i := range counts {
		counts[i] = ring.at(ring.start + i)
	}
	return Buckets{Offset: ring.start, Counts: counts}
}

// PositiveBuckets returns a detached copy of the positive bucket range.
func (h *Histogram) PositiveBuckets() Buckets {
	return bucketsOf(&h.positive)
}

// NegativeBuckets returns a detached copy of the negative bucket range. The
// indexes describe absolute magnitudes.
func (h *Histogram) NegativeBuckets() Buckets {
	return bucketsOf(&h.negative)
}

// Positive returns populated positive buckets in increasing index order.
func (h *Histogram) Positive() []Bucket {
	return populatedBuckets(&h.positive)
}

// Negative returns populated negative buckets ordered by increasing absolute
// magnitude.
func (h *Histogram) Negative() []Bucket {
	return populatedBuckets(&h.negative)
}

func populatedBuckets(ring *bucketRing) []Bucket {
	var buckets []Bucket
	ring.forEach(func(index int, count uint64) {
		if count != 0 {
			buckets = append(buckets, Bucket{Index: index, Count: count})
		}
	})
	return buckets
}

// Downscale reduces the scale by n levels, merging adjacent bucket pairs at
// each level. Counts, sum, minimum, and maximum are unchanged.
func (h *Histogram) Downscale(n int) error {
	if n < 0 {
		return fmt.Errorf("%w: negative downscale count", ErrInvalidConfig)
	}
	if h.scale-n < h.minScale {
		return fmt.Errorf("%w: downscale below MinScale", ErrInvalidConfig)
	}
	for range n {
		if !h.downscaleOne() {
			return ErrMaxSizeExceeded
		}
	}
	return nil
}

func (h *Histogram) downscaleOne() bool {
	if h.scale <= h.minScale {
		return false
	}
	h.scale--
	h.positive.downsample()
	h.negative.downsample()
	return true
}
