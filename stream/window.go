package stream

// Window is a half-open event-time interval [Start, End).
type Window struct {
	Start int64
	End   int64
}

// Contains reports whether timestamp falls inside the window.
func (w Window) Contains(timestamp int64) bool {
	return timestamp >= w.Start && timestamp < w.End
}

// Aggregator folds record values into an accumulator and produces the value
// emitted for a window. Implementations must be deterministic; the
// accumulator is stored in the key-value state via encoding/gob, so custom
// accumulator types must be gob-compatible when checkpoints are persisted.
type Aggregator interface {
	// Add folds record into the accumulator acc (nil for the first record).
	Add(acc any, record Record) any
	// Result extracts the output value from the accumulator.
	Result(acc any) float64
}

// SumAggregator sums record values into a float64 accumulator.
type SumAggregator struct{}

// Add implements Aggregator.
func (SumAggregator) Add(acc any, record Record) any {
	if acc == nil {
		return record.Value
	}
	return acc.(float64) + record.Value
}

// Result implements Aggregator.
func (SumAggregator) Result(acc any) float64 {
	if acc == nil {
		return 0
	}
	return acc.(float64)
}

// CountAggregator counts records into an int64 accumulator.
type CountAggregator struct{}

// Add implements Aggregator.
func (CountAggregator) Add(acc any, _ Record) any {
	if acc == nil {
		return int64(1)
	}
	return acc.(int64) + 1
}

// Result implements Aggregator.
func (CountAggregator) Result(acc any) float64 {
	if acc == nil {
		return 0
	}
	return float64(acc.(int64))
}

// tumblingWindow assigns timestamp to the half-open tumbling window of size
// windowSize. Floor division keeps windows aligned for negative timestamps.
func tumblingWindow(timestamp, windowSize int64) Window {
	if windowSize <= 0 {
		panic("stream: window size must be positive")
	}
	idx := floorDiv(timestamp, windowSize)
	start := idx * windowSize
	return Window{Start: start, End: start + windowSize}
}

// floorDiv returns the mathematical floor of a/b for b > 0.
func floorDiv(a, b int64) int64 {
	q := a / b
	r := a % b
	if r != 0 && ((a < 0) != (b < 0)) {
		q--
	}
	return q
}

// windowMeta records whether a window has already fired. Fired windows keep
// their accumulator until AllowedLateness expires so late records can produce
// incremental corrections.
type windowMeta struct {
	Fired bool
}

// windowState is the gob-persisted state of one (key, window) aggregate.
type windowState struct {
	Window Window
	Acc    any
	Fired  bool
}
