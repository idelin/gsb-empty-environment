package stream

import (
	"errors"
	"sync"
	"time"
)

// Element kind tags. Every element carried by an input channel is one of
// a data record, a watermark or a checkpoint barrier.
const (
	KindRecord    = 0
	KindWatermark = 1
	KindBarrier   = 2
)

// MinWatermark is the initial event-time watermark: the minimum representable
// int64 timestamp minus one, i.e. no timestamp has been observed yet.
const MinWatermark = int64(-1) << 63

// Record is a keyed data record positioned on the event-time axis.
type Record struct {
	Key       string
	Timestamp int64
	Value     float64
}

// Element is the uniform envelope pushed into an input channel. Exactly one
// of Record/Watermark/Barrier is meaningful according to Kind.
type Element struct {
	Kind      int
	Record    Record
	Watermark int64
	BarrierID int64
	// Seq is assigned by the operator at ingress and defines the global
	// arrival order used when draining blocked channels.
	Seq int64
}

// IsBarrier reports whether the element is a checkpoint barrier.
func (e Element) IsBarrier() bool { return e.Kind == KindBarrier }

// IsWatermark reports whether the element is a watermark.
func (e Element) IsWatermark() bool { return e.Kind == KindWatermark }

// IsRecord reports whether the element is a data record.
func (e Element) IsRecord() bool { return e.Kind == KindRecord }

// NewRecord builds a data-record element.
func NewRecord(r Record) Element {
	return Element{Kind: KindRecord, Record: r}
}

// NewWatermark builds a watermark element with the given timestamp.
func NewWatermark(ts int64) Element {
	return Element{Kind: KindWatermark, Watermark: ts}
}

// NewBarrier builds a checkpoint barrier element.
func NewBarrier(checkpointID int64) Element {
	return Element{Kind: KindBarrier, BarrierID: checkpointID}
}

// LogEntry kinds emitted by an operator through its Output.
const (
	LogWindow    = 0 // window result (initial firing or incremental correction)
	LogLate      = 1 // record dropped to the late side output
	LogWatermark = 2 // forwarded global watermark
	LogBarrier   = 3 // broadcast checkpoint barrier
	LogIdle      = 4 // channel idle/active marker
)

// WindowResult is a single window aggregation output. Corrected is true when
// the result is an incremental correction emitted for a late record that
// arrived within AllowedLateness of an already fired window.
type WindowResult struct {
	Key       string
	Window    Window
	Value     float64
	Corrected bool
}

// LogEntry is one deterministic event in an operator's output log.
type LogEntry struct {
	Kind      int
	Window    WindowResult
	Late      Record
	Watermark int64
	BarrierID int64
	Channel   string
	Idle      bool
	Seq       int64
}

// Output receives everything an operator emits downstream. Implementations
// must be safe for concurrent use when asynchronous checkpointing is enabled.
type Output interface {
	EmitWindow(result WindowResult)
	EmitLate(record Record)
	EmitWatermark(ts int64)
	EmitBarrier(checkpointID int64)
	EmitIdle(channel string, idle bool)
}

// SliceOutput is an in-memory Output that records every emission in order.
// It is safe for concurrent use and is the default sink used by tests and
// by callers that need deterministic replay comparison.
type SliceOutput struct {
	mu      sync.Mutex
	entries []LogEntry
	seq     int64
}

// Entries returns a copy of the output log.
func (o *SliceOutput) Entries() []LogEntry {
	o.mu.Lock()
	defer o.mu.Unlock()
	out := make([]LogEntry, len(o.entries))
	copy(out, o.entries)
	return out
}

// Len returns the number of logged entries.
func (o *SliceOutput) Len() int {
	o.mu.Lock()
	defer o.mu.Unlock()
	return len(o.entries)
}

// Reset discards all logged entries.
func (o *SliceOutput) Reset() {
	o.mu.Lock()
	defer o.mu.Unlock()
	o.entries = nil
	o.seq = 0
}

func (o *SliceOutput) append(entry LogEntry) {
	o.mu.Lock()
	defer o.mu.Unlock()
	o.seq++
	entry.Seq = o.seq
	o.entries = append(o.entries, entry)
}

// EmitWindow logs a window result.
func (o *SliceOutput) EmitWindow(result WindowResult) {
	o.append(LogEntry{Kind: LogWindow, Window: result})
}

// EmitLate logs a record routed to the late side output.
func (o *SliceOutput) EmitLate(record Record) {
	o.append(LogEntry{Kind: LogLate, Late: record})
}

// EmitWatermark logs a forwarded global watermark.
func (o *SliceOutput) EmitWatermark(ts int64) {
	o.append(LogEntry{Kind: LogWatermark, Watermark: ts})
}

// EmitBarrier logs a broadcast checkpoint barrier.
func (o *SliceOutput) EmitBarrier(checkpointID int64) {
	o.append(LogEntry{Kind: LogBarrier, BarrierID: checkpointID})
}

// EmitIdle logs an idle/active transition of an input channel.
func (o *SliceOutput) EmitIdle(channel string, idle bool) {
	o.append(LogEntry{Kind: LogIdle, Channel: channel, Idle: idle})
}

// Clock abstracts processing time so idle-source timeouts are deterministic
// under test.
type Clock interface {
	Now() time.Time
}

// systemClock uses wall-clock processing time.
type systemClock struct{}

func (systemClock) Now() time.Time { return time.Now() }

// ManualClock is a deterministic, user-advanced Clock for tests and replay
// drivers.
type ManualClock struct {
	mu  sync.Mutex
	now time.Time
}

// NewManualClock creates a ManualClock at the given instant.
func NewManualClock(start time.Time) *ManualClock {
	return &ManualClock{now: start}
}

// Now returns the current simulated processing time.
func (c *ManualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

// Advance moves the simulated clock forward by d.
func (c *ManualClock) Advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(d)
}

// Set jumps the simulated clock to t.
func (c *ManualClock) Set(t time.Time) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = t
}

// Sentinel errors returned by the runtime.
var (
	// ErrUnknownChannel is returned when an element targets a channel that
	// was not declared when constructing the operator.
	ErrUnknownChannel = errors.New("stream: unknown input channel")
	// ErrBarrierMismatch is returned when a barrier for a different
	// checkpoint arrives while another checkpoint is still aligning.
	ErrBarrierMismatch = errors.New("stream: overlapping checkpoint barriers are not supported")
	// ErrNoPendingCheckpoint is returned when no checkpoint is in flight.
	ErrNoPendingCheckpoint = errors.New("stream: no pending checkpoint")
	// ErrCheckpointNotFound is returned by stores for an unknown id.
	ErrCheckpointNotFound = errors.New("stream: checkpoint not found")
)
