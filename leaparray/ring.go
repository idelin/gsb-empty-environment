package leaparray

import (
	"errors"
	"sync"
	"sync/atomic"
)

// slot guards reuse of a single ring position. The wrap pointer itself is
// installed atomically, while resetMu serializes competing resets of an
// expired bucket.
type slot struct {
	wrap    atomic.Pointer[WindowWrap]
	resetMu sync.Mutex
}

// LeapArray is a ring of sampleCount windows, each intervalMs milliseconds
// long. The covered sliding span is therefore sampleCount * intervalMs.
type LeapArray struct {
	sampleCount int
	intervalMs  int64
	slots       []slot
	clock       Clock

	// inflight counts currently executing calls across the whole array. It is
	// independent of bucket turnover: a request always decrements the same
	// counter it incremented, even when its bucket slot has been recycled.
	inflight atomic.Int64
}

// New creates a LeapArray driven by the wall clock.
//   - sampleCount is the number of buckets in the ring (must be > 0).
//   - intervalMs is the length of one bucket in milliseconds (must be > 0).
func New(sampleCount int, intervalMs int64) (*LeapArray, error) {
	return NewWithClock(sampleCount, intervalMs, SystemClock{})
}

// NewWithClock creates a LeapArray driven by the supplied Clock, which is
// primarily useful for deterministic tests.
func NewWithClock(sampleCount int, intervalMs int64, clock Clock) (*LeapArray, error) {
	if sampleCount <= 0 {
		return nil, errors.New("leaparray: sampleCount must be positive")
	}
	if intervalMs <= 0 {
		return nil, errors.New("leaparray: intervalMs must be positive")
	}
	if clock == nil {
		return nil, errors.New("leaparray: clock must not be nil")
	}
	return &LeapArray{
		sampleCount: sampleCount,
		intervalMs:  intervalMs,
		slots:       make([]slot, sampleCount),
		clock:       clock,
	}, nil
}

// SampleCount returns the ring size.
func (la *LeapArray) SampleCount() int { return la.sampleCount }

// IntervalMs returns the bucket length in milliseconds.
func (la *LeapArray) IntervalMs() int64 { return la.intervalMs }

// SpanMs returns the total sliding-window length in milliseconds.
func (la *LeapArray) SpanMs() int64 { return la.intervalMs * int64(la.sampleCount) }

func (la *LeapArray) nowMs() int64 { return la.clock.Now().UnixMilli() }

// calculateWindowStart aligns the supplied millisecond timestamp down to the
// boundary of its window.
func (la *LeapArray) calculateWindowStart(timeMs int64) int64 {
	return timeMs - timeMs%la.intervalMs
}

// calculateIdx maps an aligned window start to a ring position.
func (la *LeapArray) calculateIdx(windowStartMs int64) int {
	return int(windowStartMs/la.intervalMs) % la.sampleCount
}

// CurrentWindow returns the window valid at the current instant, installing or
// resetting a ring slot as necessary. It never returns nil.
//
// Reuse protocol for an occupied, expired slot:
//  1. Only one goroutine at a time enters the per-slot reset critical section.
//  2. windowStart is re-checked under the lock: a winner may have already
//     recycled the slot, in which case the current window is returned as-is.
//  3. The bucket counters are zeroed first and only then is windowStart
//     published. Atomic operations guarantee that any goroutine observing the
//     new start also observes the zeroed counters, so no value from the
//     previous period ever leaks into the new window.
func (la *LeapArray) CurrentWindow() *WindowWrap {
	for {
		now := la.nowMs()
		windowStart := la.calculateWindowStart(now)
		idx := la.calculateIdx(windowStart)
		s := &la.slots[idx]

		old := s.wrap.Load()
		if old == nil {
			fresh := &WindowWrap{}
			fresh.windowStart.Store(windowStart)
			// First-touch CAS: all racing goroutines converge on one
			// installed wrap; losers discard their unused instance.
			if s.wrap.CompareAndSwap(nil, fresh) {
				return fresh
			}
			continue
		}

		oldStart := old.windowStart.Load()
		if oldStart == windowStart {
			return old
		}
		if windowStart > oldStart {
			// The slot still belongs to an earlier window and must be reset.
			s.resetMu.Lock()
			current := s.wrap.Load()
			curStart := current.windowStart.Load()
			if curStart == windowStart {
				// Another goroutine recycled this slot already.
				s.resetMu.Unlock()
				return current
			}
			if curStart > windowStart {
				// Clock moved backwards or an even newer window won the slot.
				s.resetMu.Unlock()
				continue
			}
			current.bucket.reset()
			// Publish the new window only after counters are zeroed.
			current.windowStart.Store(windowStart)
			s.resetMu.Unlock()
			return current
		}
		// windowStart < oldStart means a backward clock jump; retry against
		// the freshly observed state instead of mutating a newer window.
	}
}

// WindowStart returns the aligned start timestamp of the current window.
func (la *LeapArray) WindowStart() int64 {
	return la.CurrentWindow().WindowStart()
}

func (la *LeapArray) isWindowDeprecated(nowMs, windowStartMs int64) bool {
	return nowMs-windowStartMs >= la.SpanMs()
}

// validWindows walks the ring and returns every window whose data still falls
// inside the sliding span, ordered oldest to newest.
func (la *LeapArray) validWindows(nowMs int64) []*WindowWrap {
	out := make([]*WindowWrap, 0, la.sampleCount)
	for i := range la.slots {
		w := la.slots[i].wrap.Load()
		if w == nil {
			continue
		}
		start := w.windowStart.Load()
		if start < 0 || la.isWindowDeprecated(nowMs, start) {
			continue
		}
		out = append(out, w)
	}
	// A stable oldest-to-newest order keeps aggregation deterministic.
	for i := 1; i < len(out); i++ {
		for j := i; j > 0 && out[j].windowStart.Load() < out[j-1].windowStart.Load(); j-- {
			out[j], out[j-1] = out[j-1], out[j]
		}
	}
	return out
}

// Values returns all currently valid windows, oldest to newest.
func (la *LeapArray) Values() []*WindowWrap {
	return la.validWindows(la.nowMs())
}

// Snapshot is an immutable point-in-time aggregate of all windows inside the
// sliding span.
type Snapshot struct {
	Pass       int64
	Block      int64
	Success    int64
	Error      int64
	Slow       int64
	RTSumMs    int64
	RTSamples  int64
	MaxRtMs    int64
	MinRtMs    int64
	WindowSize int
}

// Completed returns the total number of finished calls (success plus error).
func (s Snapshot) Completed() int64 { return s.Success + s.Error }

// ErrorRatio returns Error / Completed, or 0 when no call completed.
func (s Snapshot) ErrorRatio() float64 {
	completed := s.Completed()
	if completed == 0 {
		return 0
	}
	return float64(s.Error) / float64(completed)
}

// SlowRatio returns Slow / Completed, or 0 when no call completed.
func (s Snapshot) SlowRatio() float64 {
	completed := s.Completed()
	if completed == 0 {
		return 0
	}
	return float64(s.Slow) / float64(completed)
}

// AvgRtMs returns the mean response time in milliseconds, or 0 when no
// samples exist.
func (s Snapshot) AvgRtMs() float64 {
	if s.RTSamples == 0 {
		return 0
	}
	return float64(s.RTSumMs) / float64(s.RTSamples)
}

// SnapshotNow aggregates every valid window at the current instant.
func (la *LeapArray) SnapshotNow() Snapshot {
	now := la.nowMs()
	wins := la.validWindows(now)
	agg := &MetricBucket{}
	for _, w := range wins {
		agg.add(w.Bucket())
	}
	return Snapshot{
		Pass:       agg.Pass(),
		Block:      agg.Block(),
		Success:    agg.Success(),
		Error:      agg.Error(),
		Slow:       agg.Slow(),
		RTSumMs:    agg.RTSumMs(),
		RTSamples:  agg.RTSamples(),
		MaxRtMs:    agg.MaxRtMs(),
		MinRtMs:    agg.MinRtMs(),
		WindowSize: len(wins),
	}
}

// Reset zeroes every slot's counters and the in-flight counter without
// changing installed window timestamps. Used when a breaker starts a fresh
// observation period.
func (la *LeapArray) Reset() {
	for i := range la.slots {
		la.slots[i].resetMu.Lock()
		if w := la.slots[i].wrap.Load(); w != nil {
			w.bucket.reset()
		}
		la.slots[i].resetMu.Unlock()
	}
	la.inflight.Store(0)
}

// IncreaseInFlight marks one more executing call.
func (la *LeapArray) IncreaseInFlight() { la.inflight.Add(1) }

// DecreaseInFlight marks completion of one executing call.
func (la *LeapArray) DecreaseInFlight() { la.inflight.Add(-1) }

// CurrentInFlight returns the number of calls currently executing.
func (la *LeapArray) CurrentInFlight() int64 { return la.inflight.Load() }

// AddPass records one admitted request in the current window.
func (la *LeapArray) AddPass() {
	la.CurrentWindow().Bucket().pass.Add(1)
}

// AddBlock records one rejected request in the current window.
func (la *LeapArray) AddBlock() {
	la.CurrentWindow().Bucket().block.Add(1)
}

// AddSuccess records one successful completed call.
func (la *LeapArray) AddSuccess(rtMs int64) {
	b := la.CurrentWindow().Bucket()
	b.success.Add(1)
	b.recordRT(rtMs)
}

// AddError records one failed completed call.
func (la *LeapArray) AddError(rtMs int64) {
	b := la.CurrentWindow().Bucket()
	b.error.Add(1)
	b.recordRT(rtMs)
}

// AddSlow marks one completed call as slow (a slow call may also be a success
// or an error; the two dimensions are counted independently).
func (la *LeapArray) AddSlow() {
	la.CurrentWindow().Bucket().slow.Add(1)
}
