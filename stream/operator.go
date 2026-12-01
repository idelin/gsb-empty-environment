package stream

import (
	"fmt"
	"sync"
	"time"
)

// Config configures a multi-input window operator.
type Config struct {
	// Name is the operator label, used in error messages.
	Name string
	// Channels lists the named input channels of the DAG operator.
	Channels []string
	// Mode selects aligned or unaligned checkpoint barriers.
	Mode CheckpointMode
	// WindowSize is the event-time tumbling window length.
	WindowSize int64
	// AllowedLateness keeps a fired window around for late corrections;
	// records later than end+AllowedLateness go to the side output.
	AllowedLateness int64
	// IdleTimeout marks a channel idle when no element arrives within this
	// processing-time duration. Zero disables idle detection.
	IdleTimeout time.Duration
	// Aggregator folds records into window accumulators.
	Aggregator Aggregator
	// Store persists checkpoints. Required when checkpoints are used.
	Store CheckpointStore
	// AsyncCheckpoint persists snapshots in a goroutine when true; the
	// operator still blocks state until the in-memory snapshot is captured.
	AsyncCheckpoint bool
	// Clock supplies processing time for idle timeouts. Defaults to the
	// wall clock.
	Clock Clock
	// Output receives window results, late records, watermarks, barriers
	// and idle markers. Defaults to a fresh SliceOutput.
	Output Output
}

// Operator is a stateful multi-input DAG operator implementing exactly-once
// aligned/unaligned checkpoints and event-time windowing.
type Operator struct {
	cfg      Config
	mu       sync.Mutex
	channels map[string]*inputChannel
	order    []string
	state    *KVBackend
	agg      Aggregator
	output   Output
	clock    Clock
	store    CheckpointStore
	align    *alignment
	globalWM int64
	seq      int64

	pendingWG sync.WaitGroup
	pendingMu sync.Mutex
	pendingID int64
	saveErr   error
}

// inputChannel is the per-channel barrier and watermark state.
type inputChannel struct {
	name            string
	watermark       int64
	idle            bool
	lastActivity    time.Time
	blocked         bool
	arrived         bool
	buffer          []Element
	deliveredOffset int64
	committedOffset int64
}

// alignment tracks the in-flight checkpoint barrier.
type alignment struct {
	barrierID int64
	arrived   map[string]bool
	// buffers holds, for every blocked channel, the elements buffered
	// after its barrier, in per-channel ingress order.
	buffers map[string][]Element
}

// NewOperator constructs an operator from cfg and validates it.
func NewOperator(cfg Config) (*Operator, error) {
	if len(cfg.Channels) == 0 {
		return nil, fmt.Errorf("stream: operator %q requires at least one input channel", cfg.Name)
	}
	if cfg.WindowSize <= 0 {
		return nil, fmt.Errorf("stream: operator %q requires a positive window size", cfg.Name)
	}
	if cfg.Aggregator == nil {
		return nil, fmt.Errorf("stream: operator %q requires an aggregator", cfg.Name)
	}
	clock := cfg.Clock
	if clock == nil {
		clock = systemClock{}
	}
	output := cfg.Output
	if output == nil {
		output = &SliceOutput{}
	}
	seen := make(map[string]bool, len(cfg.Channels))
	op := &Operator{
		cfg:      cfg,
		channels: make(map[string]*inputChannel, len(cfg.Channels)),
		state:    NewKVBackend(),
		agg:      cfg.Aggregator,
		output:   output,
		clock:    clock,
		store:    cfg.Store,
		globalWM: MinWatermark,
	}
	now := clock.Now()
	for _, name := range cfg.Channels {
		if name == "" {
			return nil, fmt.Errorf("stream: operator %q has an empty channel name", cfg.Name)
		}
		if seen[name] {
			return nil, fmt.Errorf("stream: operator %q has duplicate channel %q", cfg.Name, name)
		}
		seen[name] = true
		op.order = append(op.order, name)
		op.channels[name] = &inputChannel{
			name:         name,
			watermark:    MinWatermark,
			lastActivity: now,
		}
	}
	return op, nil
}

// Name returns the configured operator name.
func (op *Operator) Name() string { return op.cfg.Name }

// Output returns the sink the operator emits into.
func (op *Operator) Output() Output { return op.output }

// GlobalWatermark returns the current global event-time watermark.
func (op *Operator) GlobalWatermark() int64 {
	op.mu.Lock()
	defer op.mu.Unlock()
	return op.globalWM
}

// ChannelWatermark returns the last watermark observed on channel.
func (op *Operator) ChannelWatermark(channel string) (int64, error) {
	op.mu.Lock()
	defer op.mu.Unlock()
	ch, ok := op.channels[channel]
	if !ok {
		return MinWatermark, fmt.Errorf("%w: %q", ErrUnknownChannel, channel)
	}
	return ch.watermark, nil
}

// IsIdle reports whether channel is currently marked idle.
func (op *Operator) IsIdle(channel string) (bool, error) {
	op.mu.Lock()
	defer op.mu.Unlock()
	ch, ok := op.channels[channel]
	if !ok {
		return false, fmt.Errorf("%w: %q", ErrUnknownChannel, channel)
	}
	return ch.idle, nil
}

// Blocked reports whether channel is currently held at a checkpoint barrier.
func (op *Operator) Blocked(channel string) (bool, error) {
	op.mu.Lock()
	defer op.mu.Unlock()
	ch, ok := op.channels[channel]
	if !ok {
		return false, fmt.Errorf("%w: %q", ErrUnknownChannel, channel)
	}
	return ch.blocked, nil
}

func (op *Operator) channel(channel string) (*inputChannel, error) {
	ch, ok := op.channels[channel]
	if !ok {
		return nil, fmt.Errorf("%w: %q", ErrUnknownChannel, channel)
	}
	return ch, nil
}

func (op *Operator) nextSeq() int64 {
	op.seq++
	return op.seq
}

// markActivity reactivates an idle channel when a new element arrives.
func (op *Operator) markActivity(ch *inputChannel) bool {
	ch.lastActivity = op.clock.Now()
	if ch.idle {
		ch.idle = false
		op.output.EmitIdle(ch.name, false)
		return true
	}
	return false
}

// PushRecord delivers a data record on channel.
func (op *Operator) PushRecord(channel string, record Record) error {
	op.mu.Lock()
	defer op.mu.Unlock()
	ch, err := op.channel(channel)
	if err != nil {
		return err
	}
	reactivated := op.markActivity(ch)
	elem := NewRecord(record)
	elem.Seq = op.nextSeq()
	ch.deliveredOffset++
	if ch.blocked {
		ch.buffer = append(ch.buffer, elem)
		return nil
	}
	ch.committedOffset++
	op.processRecord(record)
	if reactivated {
		op.recomputeWatermark()
	}
	return nil
}

// PushWatermark delivers a channel watermark. Watermarks never move
// backwards on a channel.
func (op *Operator) PushWatermark(channel string, ts int64) error {
	op.mu.Lock()
	defer op.mu.Unlock()
	ch, err := op.channel(channel)
	if err != nil {
		return err
	}
	reactivated := op.markActivity(ch)
	if ts <= ch.watermark {
		if reactivated {
			op.recomputeWatermark()
		}
		return nil
	}
	ch.deliveredOffset++
	elem := NewWatermark(ts)
	elem.Seq = op.nextSeq()
	if ch.blocked {
		ch.buffer = append(ch.buffer, elem)
		return nil
	}
	op.applyWatermark(ch, ts)
	if reactivated {
		op.recomputeWatermark()
	}
	return nil
}

// PushBarrier delivers a checkpoint barrier on channel.
func (op *Operator) PushBarrier(channel string, checkpointID int64) error {
	op.mu.Lock()
	defer op.mu.Unlock()
	ch, err := op.channel(channel)
	if err != nil {
		return err
	}
	reactivated := op.markActivity(ch)
	_ = op.nextSeq()
	if op.align == nil {
		op.align = &alignment{
			barrierID: checkpointID,
			arrived:   make(map[string]bool, len(op.order)),
			buffers:   make(map[string][]Element, len(op.order)),
		}
	} else if op.align.barrierID != checkpointID {
		return fmt.Errorf("%w: aligning %d, got %d on %q",
			ErrBarrierMismatch, op.align.barrierID, checkpointID, channel)
	}
	if op.align.arrived[channel] {
		return nil
	}
	op.align.arrived[channel] = true
	ch.arrived = true
	ch.blocked = true
	if op.cfg.Mode == UnalignedMode {
		// Unaligned: forward immediately; buffered records are carried in
		// the checkpoint state once alignment completes.
		op.output.EmitBarrier(checkpointID)
	}
	if op.allBarriersArrived() {
		op.completeCheckpoint()
	}
	if reactivated {
		op.recomputeWatermark()
	}
	return nil
}

func (op *Operator) allBarriersArrived() bool {
	return len(op.align.arrived) == len(op.order)
}
