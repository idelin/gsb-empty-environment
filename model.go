package promql

import (
	"math"
	"sort"
	"time"
)

const (
	// StalenessNaNPattern is the IEEE-754 bit pattern used by Prometheus for
	// staleness markers.
	StalenessNaNPattern uint64 = 0x7ff0000000000002

	// DefaultLookbackDelta is Prometheus' default instant-vector lookback.
	DefaultLookbackDelta = 5 * time.Minute
)

// IsStaleNaN reports whether value has the exact IEEE-754 staleness-marker bit
// pattern. Other NaNs, including the canonical math.NaN(), are ordinary values.
func IsStaleNaN(value float64) bool {
	return math.Float64bits(value) == StalenessNaNPattern
}

// StaleNaNValue returns the float64 carrying the Prometheus staleness marker.
func StaleNaNValue() float64 {
	return math.Float64frombits(StalenessNaNPattern)
}

// Sample is one value at one timestamp. T is Unix time in milliseconds,
// matching Prometheus' internal timestamp unit. Metric is populated for
// instant-vector samples and may be nil for raw range points.
type Sample struct {
	Metric Labels
	T      int64
	V      float64
}

// SamplePoint is an alias for Sample, for range-vector-oriented code.
type SamplePoint = Sample

// Point is an alias for Sample.
type Point = Sample

// Series is a time series and its samples.
type Series struct {
	Labels  Labels
	Samples []SamplePoint
}

// TimeSeries is an alias for Series.
type TimeSeries = Series

// Metric returns the series labels.
func (s Series) Metric() Labels {
	return s.Labels
}

// Matrix is a set of time series.
type Matrix []Series

// SeriesSet is an alias for Matrix.
type SeriesSet = Matrix

// VectorSample is an alias for Sample.
type VectorSample = Sample

// Vector is an instant vector.
type Vector []Sample

// Labels returns the sample's label set.
func (s Sample) Labels() Labels {
	return s.Metric
}

// Label returns one label value from the sample.
func (s Sample) Label(name string) string {
	return s.Metric[name]
}

// Timestamp converts t to Unix milliseconds.
func Timestamp(t time.Time) int64 {
	return t.UnixMilli()
}

// Time converts Unix milliseconds to a time.Time.
func Time(milliseconds int64) time.Time {
	return time.UnixMilli(milliseconds)
}

type sortedPointSlice []SamplePoint

func (s sortedPointSlice) Len() int           { return len(s) }
func (s sortedPointSlice) Less(i, j int) bool { return s[i].T < s[j].T }
func (s sortedPointSlice) Swap(i, j int)      { s[i], s[j] = s[j], s[i] }

func sortedPoints(points []SamplePoint) []SamplePoint {
	out := append([]SamplePoint(nil), points...)
	sort.Stable(sortedPointSlice(out))
	return out
}

func sortedVector(v Vector) Vector {
	out := append(Vector(nil), v...)
	sort.SliceStable(out, func(i, j int) bool {
		return out[i].Metric.Canonical() < out[j].Metric.Canonical()
	})
	return out
}

func sortedMatrix(m Matrix) Matrix {
	out := make(Matrix, len(m))
	for i, series := range m {
		out[i] = Series{Labels: cloneLabels(series.Labels), Samples: sortedPoints(series.Samples)}
	}
	sort.SliceStable(out, func(i, j int) bool {
		return out[i].Labels.Canonical() < out[j].Labels.Canonical()
	})
	return out
}
