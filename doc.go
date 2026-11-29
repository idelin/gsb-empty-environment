// Package exponentialhistogram implements the OpenTelemetry native base-2
// exponential histogram.
//
// Buckets use base = 2^(2^-scale). A bucket with index i covers
// (base^i, base^(i+1)], so values exactly on a power-of-two boundary belong to
// the preceding bucket. Positive and negative observations are aggregated
// independently, while values in [-ZeroThreshold, +ZeroThreshold] are counted
// in a zero bucket.
//
// Each sign keeps at most MaxSize adjacent buckets. When a new observation
// would exceed that span, the histogram automatically reduces its scale,
// repeatedly merging bucket pairs 2k and 2k+1 into bucket k until both sides
// fit. Count, sum, minimum, and maximum are preserved through every reduction.
//
// Histograms with different scales, offsets, and zero thresholds can be
// merged. Quantile estimates interpolate geometrically within a bucket.
//
// The package has no dependencies outside the Go standard library.
package exponentialhistogram
