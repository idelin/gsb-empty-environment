package promql

import (
	"fmt"
	"math"
	"sort"
)

// AggregateOp identifies an aggregation operator.
type AggregateOp string

const (
	AggSum   AggregateOp = "sum"
	AggAvg   AggregateOp = "avg"
	AggMin   AggregateOp = "min"
	AggMax   AggregateOp = "max"
	AggCount AggregateOp = "count"
	AggTopK  AggregateOp = "topk"

	// Convenience aliases.
	SumOp   = AggSum
	AvgOp   = AggAvg
	MinOp   = AggMin
	MaxOp   = AggMax
	CountOp = AggCount
	TopKOp  = AggTopK
)

// Aggregation describes a PromQL aggregation.
//
// By and Without are mutually exclusive. A non-nil By selects by-mode, a
// non-nil Without selects without-mode, and both nil aggregate all samples into
// one group. K is used only by topk.
type Aggregation struct {
	Op      AggregateOp
	By      []string
	Without []string
	K       int
}

// Aggregate evaluates a grouping aggregation. In by/without modes the result
// labels contain the grouping labels; topk instead returns selected input
// samples with their original labels, as PromQL does.
func Aggregate(vector Vector, aggregation Aggregation) (Vector, error) {
	if aggregation.By != nil && aggregation.Without != nil {
		return nil, fmt.Errorf("promql: by and without are mutually exclusive")
	}

	switch aggregation.Op {
	case AggSum, AggAvg, AggMin, AggMax, AggCount:
		return aggregateGrouping(vector, aggregation)
	case AggTopK:
		return aggregateTopK(vector, aggregation)
	default:
		return nil, fmt.Errorf("promql: unsupported aggregation %q", aggregation.Op)
	}
}

// EvalAggregation is an alias for Aggregate.
func EvalAggregation(vector Vector, aggregation Aggregation) (Vector, error) {
	return Aggregate(vector, aggregation)
}

// AggregateTopK is a convenient topk(k, vector) entry point.
func AggregateTopK(vector Vector, k int, by, without []string) (Vector, error) {
	return Aggregate(vector, Aggregation{Op: AggTopK, K: k, By: by, Without: without})
}

type aggregationGroup struct {
	labels Labels
	count  int
	value  float64
	seen   bool
	time   int64
}

func aggregateGrouping(vector Vector, aggregation Aggregation) (Vector, error) {
	groups := make(map[string]*aggregationGroup)

	for _, sample := range vector {
		if IsStaleNaN(sample.V) {
			continue
		}
		labels := aggregationLabels(sample.Metric, aggregation)
		key := labels.Canonical()
		group := groups[key]
		if group == nil {
			group = &aggregationGroup{labels: labels, time: sample.T}
			groups[key] = group
		}
		if sample.T > group.time {
			group.time = sample.T
		}
		group.count++
		if !group.seen {
			group.value = sample.V
			group.seen = true
			continue
		}

		switch aggregation.Op {
		case AggSum, AggAvg:
			group.value += sample.V
		case AggMin:
			if math.IsNaN(group.value) || (!math.IsNaN(sample.V) && sample.V < group.value) {
				group.value = sample.V
			}
		case AggMax:
			if math.IsNaN(group.value) || (!math.IsNaN(sample.V) && sample.V > group.value) {
				group.value = sample.V
			}
		case AggCount:
			// group.count is the result.
		}
	}

	keys := make([]string, 0, len(groups))
	for key := range groups {
		keys = append(keys, key)
	}
	sort.Strings(keys)

	out := make(Vector, 0, len(keys))
	for _, key := range keys {
		group := groups[key]
		value := group.value
		switch aggregation.Op {
		case AggAvg:
			value /= float64(group.count)
		case AggCount:
			value = float64(group.count)
		}
		out = append(out, Sample{
			Metric: group.labels.Clone(),
			T:      group.time,
			V:      value,
		})
	}
	return sortedVector(out), nil
}

func aggregationLabels(labels Labels, aggregation Aggregation) Labels {
	switch {
	case aggregation.By != nil:
		out := make(Labels, len(aggregation.By))
		for _, name := range aggregation.By {
			if value, ok := labels[name]; ok {
				out[name] = value
			}
		}
		return out
	case aggregation.Without != nil:
		out := cloneLabels(labels)
		for _, name := range aggregation.Without {
			delete(out, name)
		}
		delete(out, MetricName)
		return out
	default:
		return Labels{}
	}
}

func aggregateTopK(vector Vector, aggregation Aggregation) (Vector, error) {
	if aggregation.K < 0 {
		return nil, fmt.Errorf("promql: topk parameter must not be negative")
	}
	if aggregation.K == 0 {
		return Vector{}, nil
	}

	groups := make(map[string][]Sample)
	for _, sample := range vector {
		if IsStaleNaN(sample.V) {
			continue
		}
		labels := aggregationLabels(sample.Metric, aggregation)
		key := labels.Canonical()
		groups[key] = append(groups[key], sample)
	}

	keys := make([]string, 0, len(groups))
	for key := range groups {
		keys = append(keys, key)
	}
	sort.Strings(keys)

	out := make(Vector, 0, len(vector))
	for _, key := range keys {
		samples := groups[key]
		sort.SliceStable(samples, func(i, j int) bool {
			left, right := samples[i], samples[j]
			leftNaN, rightNaN := math.IsNaN(left.V), math.IsNaN(right.V)
			switch {
			case leftNaN && !rightNaN:
				return false
			case !leftNaN && rightNaN:
				return true
			case leftNaN && rightNaN:
				return left.Metric.Canonical() < right.Metric.Canonical()
			case left.V == right.V:
				return left.Metric.Canonical() < right.Metric.Canonical()
			default:
				return left.V > right.V
			}
		})
		limit := aggregation.K
		if limit > len(samples) {
			limit = len(samples)
		}
		for _, sample := range samples[:limit] {
			sample.Metric = cloneLabels(sample.Metric)
			out = append(out, sample)
		}
	}
	return sortedVector(out), nil
}
