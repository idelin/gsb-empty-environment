package adaptiveplan

import (
	"fmt"
	"math"
	"reflect"
)

// SelectivityRange is an estimated selectivity interval in [0,1].
type SelectivityRange struct {
	Point float64 `json:"point"`
	Low   float64 `json:"low"`
	High  float64 `json:"high"`
}

// NewSelectivityRange normalizes and orders a selectivity interval.
func NewSelectivityRange(point, low, high float64) SelectivityRange {
	return NormalizeSelectivityRange(point, low, high)
}

// NormalizeSelectivityRange clamps values to [0,1] and repairs ordering.
func NormalizeSelectivityRange(point, low, high float64) SelectivityRange {
	point = clampUnit(point)
	low = clampUnit(low)
	high = clampUnit(high)
	if low > point {
		low = point
	}
	if high < point {
		high = point
	}
	if low > high {
		low, high = high, low
	}
	return SelectivityRange{Point: point, Low: low, High: high}
}

// RowRange converts the selectivity interval to an estimated row interval.
func (r SelectivityRange) RowRange(totalRows int64) (lowRows, pointRows, highRows int64) {
	total := float64(maxInt64(totalRows, 0))
	return int64(math.Round(r.Low * total)),
		int64(math.Round(r.Point * total)),
		int64(math.Round(r.High * total))
}

// MultiplySelectivity combines independent predicate selectivities with AND.
func MultiplySelectivity(left, right SelectivityRange) SelectivityRange {
	return NormalizeSelectivityRange(
		left.Point*right.Point,
		left.Low*right.Low,
		left.High*right.High,
	)
}

func clampUnit(value float64) float64 {
	if math.IsNaN(value) {
		return 0
	}
	return math.Max(0, math.Min(1, value))
}

func maxInt64(left, right int64) int64 {
	if left > right {
		return left
	}
	return right
}

// deviationRatio returns a symmetric multiplicative deviation. For example,
// actual=900000 and estimate=1000 yields 900.
func deviationRatio(actualRows, estimatedRows float64) float64 {
	if estimatedRows <= 0 {
		if actualRows <= 0 {
			return 1
		}
		return math.Inf(1)
	}
	if actualRows <= 0 {
		return math.Inf(1)
	}
	return math.Max(actualRows/estimatedRows, estimatedRows/actualRows)
}

// MCVEntry is a most-common-value histogram entry. Selectivity may be omitted;
// Rows and TotalRows then determine it.
type MCVEntry struct {
	Value       any
	Rows        int64
	Selectivity float64
}

// EquiHeightBucket is one equal-frequency histogram bucket. Rows is the number
// of table rows represented by the bucket and DistinctValues is its NDV.
type EquiHeightBucket struct {
	Lower          any
	Upper          any
	UpperInclusive bool
	Rows           int64
	DistinctValues int64
}

// ColumnHistogram contains MCV entries and equi-height buckets for one column.
type ColumnHistogram struct {
	Table     string
	Column    string
	TotalRows int64
	NullRows  int64
	MCVs      []MCVEntry
	Buckets   []EquiHeightBucket
}

const (
	mcvRelativeUncertainty    = 0.02
	bucketRelativeUncertainty = 0.75
)

// Estimate estimates the equality selectivity interval for a bound value.
func (h *ColumnHistogram) Estimate(value any) SelectivityRange {
	return h.EstimateWithUncertainty(value, mcvRelativeUncertainty, bucketRelativeUncertainty)
}

// EstimateWithUncertainty allows callers to tune interval width.
func (h *ColumnHistogram) EstimateWithUncertainty(value any, mcvRelative, bucketRelative float64) SelectivityRange {
	if h == nil {
		return SelectivityRange{Point: 0.1, Low: 0, High: 1}
	}
	if mcvRelative < 0 {
		mcvRelative = mcvRelativeUncertainty
	}
	if bucketRelative < 0 {
		bucketRelative = bucketRelativeUncertainty
	}

	for i := range h.MCVs {
		mcv := h.MCVs[i]
		if ValuesEqual(mcv.Value, value) {
			point := mcv.Selectivity
			if point <= 0 && h.TotalRows > 0 {
				point = float64(mcv.Rows) / float64(h.TotalRows)
			}
			return intervalAround(clampUnit(point), mcvRelative)
		}
	}

	for i := range h.Buckets {
		bucket := h.Buckets[i]
		if bucketContains(bucket, value) {
			totalRows := float64(maxInt64(h.TotalRows, 1))
			rows := math.Max(0, float64(bucket.Rows))
			distinct := math.Max(1, float64(bucket.DistinctValues))
			point := clampUnit(rows / totalRows / distinct)
			return NormalizeSelectivityRange(
				point,
				point*(1-bucketRelative),
				point*(1+bucketRelative),
			)
		}
	}

	// A value absent from both MCV and range buckets cannot be localized.
	return SelectivityRange{Point: 0.1, Low: 0, High: 1}
}

// HistogramSkewRatio returns max/min positive representative selectivity.
// It is used by the Plan Stability Check to detect parameter-skewed columns.
func HistogramSkewRatio(h *ColumnHistogram) float64 {
	if h == nil {
		return 1
	}
	rates := make([]float64, 0, len(h.MCVs)+len(h.Buckets))
	totalRows := float64(maxInt64(h.TotalRows, 1))

	for _, mcv := range h.MCVs {
		rate := mcv.Selectivity
		if rate <= 0 {
			rate = float64(mcv.Rows) / totalRows
		}
		if rate > 1e-12 {
			rates = append(rates, rate)
		}
	}
	for _, bucket := range h.Buckets {
		distinct := math.Max(1, float64(bucket.DistinctValues))
		rate := float64(maxInt64(bucket.Rows, 0)) / totalRows / distinct
		if rate > 1e-12 {
			rates = append(rates, rate)
		}
	}
	if len(rates) < 2 {
		return 1
	}

	minimum, maximum := rates[0], rates[0]
	for _, rate := range rates[1:] {
		if rate < minimum {
			minimum = rate
		}
		if rate > maximum {
			maximum = rate
		}
	}
	return maximum / minimum
}

func intervalAround(point, relative float64) SelectivityRange {
	delta := point * relative
	return NormalizeSelectivityRange(point, point-delta, point+delta)
}

func bucketContains(bucket EquiHeightBucket, value any) bool {
	if bucket.Lower == nil || bucket.Upper == nil {
		return false
	}
	lowerCmp, err := CompareValues(value, bucket.Lower)
	if err != nil || lowerCmp < 0 {
		return false
	}
	upperCmp, err := CompareValues(value, bucket.Upper)
	if err != nil || upperCmp > 0 {
		return false
	}
	return upperCmp < 0 || bucket.UpperInclusive
}

// ValuesEqual compares values across Go numeric types and uses DeepEqual for
// ordinary concrete values.
func ValuesEqual(left, right any) bool {
	if left == nil || right == nil {
		return left == nil && right == nil
	}
	if fmt.Sprintf("%T", left) == fmt.Sprintf("%T", right) {
		return deepEqual(left, right)
	}
	leftNumber, leftOK := orderedFloat(left)
	rightNumber, rightOK := orderedFloat(right)
	return leftOK && rightOK && leftNumber == rightNumber
}

func deepEqual(left, right any) bool {
	switch leftValue := left.(type) {
	case string:
		rightValue, ok := right.(string)
		return ok && leftValue == rightValue
	case bool:
		rightValue, ok := right.(bool)
		return ok && leftValue == rightValue
	default:
		return reflect.DeepEqual(left, right)
	}
}

// CompareValues orders strings and all standard numeric kinds.
func CompareValues(left, right any) (int, error) {
	if ValuesEqual(left, right) {
		return 0, nil
	}
	leftNumber, leftOK := orderedFloat(left)
	rightNumber, rightOK := orderedFloat(right)
	if leftOK && rightOK {
		switch {
		case leftNumber < rightNumber:
			return -1, nil
		case leftNumber > rightNumber:
			return 1, nil
		default:
			return 0, nil
		}
	}
	leftString, leftIsString := left.(string)
	rightString, rightIsString := right.(string)
	if leftIsString && rightIsString {
		switch {
		case leftString < rightString:
			return -1, nil
		case leftString > rightString:
			return 1, nil
		default:
			return 0, nil
		}
	}
	return 0, fmt.Errorf("adaptiveplan: cannot compare %T and %T", left, right)
}

func orderedFloat(value any) (float64, bool) {
	switch v := value.(type) {
	case int:
		return float64(v), true
	case int8:
		return float64(v), true
	case int16:
		return float64(v), true
	case int32:
		return float64(v), true
	case int64:
		return float64(v), true
	case uint:
		return float64(v), true
	case uint8:
		return float64(v), true
	case uint16:
		return float64(v), true
	case uint32:
		return float64(v), true
	case uint64:
		return float64(v), true
	case uintptr:
		return float64(v), true
	case float32:
		return float64(v), true
	case float64:
		return v, true
	default:
		return 0, false
	}
}
