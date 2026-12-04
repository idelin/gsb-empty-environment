package rtp

import (
	"sync"
	"time"
)

// JitterBufferConfig configures the bounded adaptive reordering buffer.
type JitterBufferConfig struct {
	// Capacity is the maximum number of queued packets. When full, the
	// oldest (lowest extended sequence) packet is evicted. Zero defaults
	// to 256.
	Capacity int
	// ClockRate is the RTP timestamp clock rate used to convert the A.8
	// jitter estimate to milliseconds. Zero treats timestamp units as
	// milliseconds.
	ClockRate uint32
	// MinDelay is the floor for the adaptive playout delay. Zero means no
	// floor (the target is driven by the jitter term alone); negative
	// values are treated as zero.
	MinDelay time.Duration
	// MaxDelay clamps the adaptive playout delay. Zero defaults to 300ms.
	MaxDelay time.Duration
	// JitterFactor multiplies the smoothed jitter when computing the target
	// delay: target = MinDelay + JitterFactor*Jitter. Zero defaults to 4.
	JitterFactor float64
	// HoleTimeout is how long the buffer waits for a missing head sequence
	// before advancing the playout watermark past the hole. Zero defaults
	// to 100ms.
	HoleTimeout time.Duration
}

func (c JitterBufferConfig) withDefaults() JitterBufferConfig {
	if c.Capacity <= 0 {
		c.Capacity = 256
	}
	if c.ClockRate == 0 {
		c.ClockRate = 90000
	}
	if c.MinDelay < 0 {
		c.MinDelay = 0
	}
	if c.MaxDelay <= 0 {
		c.MaxDelay = 300 * time.Millisecond
	}
	if c.MaxDelay < c.MinDelay {
		c.MaxDelay = c.MinDelay
	}
	if c.JitterFactor <= 0 {
		c.JitterFactor = 4
	}
	if c.HoleTimeout <= 0 {
		c.HoleTimeout = 100 * time.Millisecond
	}
	return c
}

// BufferedPacket is one queued RTP packet with its extended sequence and
// arrival time (milliseconds since an arbitrary monotonic epoch).
type BufferedPacket struct {
	Seq       uint32
	Packet    *Packet
	ArrivalMs int64
}

// JitterBuffer is a bounded, thread-safe reordering and adaptive-playout
// buffer. Packets are keyed by 32-bit extended sequence number; the target
// playout delay tracks the RFC 3550 A.8 jitter estimate.
type JitterBuffer struct {
	mu  sync.Mutex
	cfg JitterBufferConfig

	items map[uint32]*BufferedPacket

	// nextSeq is the playout watermark: the next extended sequence expected
	// in order.
	nextSeq uint32
	started bool

	jitter        JitterEstimator
	targetDelayMs int64

	holeActive  bool
	holeSinceMs int64

	evicted []uint32
}

// NewJitterBuffer creates a buffer with the given config (defaults applied).
func NewJitterBuffer(cfg JitterBufferConfig) *JitterBuffer {
	cfg = cfg.withDefaults()
	return &JitterBuffer{
		cfg:           cfg,
		items:         make(map[uint32]*BufferedPacket),
		targetDelayMs: cfg.MinDelay.Milliseconds(),
	}
}

// Push inserts a packet. arrivalMs is the local arrival time in milliseconds.
// It updates the adaptive jitter/delay estimate. Duplicate sequences are
// ignored and return false. When the capacity is exceeded the oldest queued
// sequence is evicted and recorded for DrainEvicted.
func (b *JitterBuffer) Push(seq uint32, pkt *Packet, arrivalMs int64) bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	if _, exists := b.items[seq]; exists {
		return false
	}
	if !b.started {
		b.nextSeq = seq
		b.started = true
	}

	arrivalUnits := MillisToClockUnits(arrivalMs, b.cfg.ClockRate)
	b.jitter.Observe(pkt.Timestamp, arrivalUnits)
	jitterMs := ClockUnitsToMillis(b.jitter.Jitter, b.cfg.ClockRate)
	minMs := b.cfg.MinDelay.Milliseconds()
	maxMs := b.cfg.MaxDelay.Milliseconds()
	target := int64(float64(minMs) + b.cfg.JitterFactor*float64(jitterMs))
	if target < minMs {
		target = minMs
	}
	if target > maxMs {
		target = maxMs
	}
	b.targetDelayMs = target

	if len(b.items) >= b.cfg.Capacity {
		oldest := b.minKeyLocked()
		delete(b.items, oldest)
		b.evicted = append(b.evicted, oldest)
		if oldest == b.nextSeq {
			b.holeActive = true
			b.holeSinceMs = arrivalMs
		}
	}
	b.items[seq] = &BufferedPacket{Seq: seq, Packet: pkt, ArrivalMs: arrivalMs}
	return true
}

// PopReady returns the next in-order packet whose playout deadline
// (arrival + adaptive target delay) has passed. It returns nil when the head
// is not ready or a hole is still within its timeout. Repeated calls with the
// same nowMs drain all currently ready contiguous packets.
func (b *JitterBuffer) PopReady(nowMs int64) *Packet {
	b.mu.Lock()
	defer b.mu.Unlock()
	for {
		head, ok := b.items[b.nextSeq]
		if ok {
			b.holeActive = false
			if nowMs < head.ArrivalMs+b.targetDelayMs {
				return nil
			}
			pkt := head.Packet
			delete(b.items, b.nextSeq)
			b.nextSeq++
			return pkt
		}
		// The head sequence is missing: wait for the hole timeout, then
		// advance the watermark past the loss.
		if !b.holeActive {
			b.holeActive = true
			b.holeSinceMs = nowMs
		}
		if nowMs-b.holeSinceMs >= b.cfg.HoleTimeout.Milliseconds() {
			b.nextSeq++
			b.holeSinceMs = nowMs
			continue
		}
		return nil
	}
}

// PopAllReady drains every ready contiguous packet at nowMs.
func (b *JitterBuffer) PopAllReady(nowMs int64) []*Packet {
	var out []*Packet
	for {
		pkt := b.PopReady(nowMs)
		if pkt == nil {
			return out
		}
		out = append(out, pkt)
	}
}

// Watermark returns the next sequence to be played (playout watermark).
func (b *JitterBuffer) Watermark() uint32 {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.nextSeq
}

// Buffered returns the number of queued packets.
func (b *JitterBuffer) Buffered() int {
	b.mu.Lock()
	defer b.mu.Unlock()
	return len(b.items)
}

// Has reports whether seq is currently queued.
func (b *JitterBuffer) Has(seq uint32) bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	_, ok := b.items[seq]
	return ok
}

// TargetDelay returns the current adaptive playout delay.
func (b *JitterBuffer) TargetDelay() time.Duration {
	b.mu.Lock()
	defer b.mu.Unlock()
	return time.Duration(b.targetDelayMs) * time.Millisecond
}

// Jitter returns the current A.8 jitter estimate in RTP clock units.
func (b *JitterBuffer) Jitter() uint32 {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.jitter.Jitter
}

// DrainEvicted returns and clears the sequences evicted due to capacity.
func (b *JitterBuffer) DrainEvicted() []uint32 {
	b.mu.Lock()
	defer b.mu.Unlock()
	out := b.evicted
	b.evicted = nil
	return out
}

// Reset clears the buffer and resets the watermark/jitter state.
func (b *JitterBuffer) Reset() {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.items = make(map[uint32]*BufferedPacket)
	b.nextSeq = 0
	b.started = false
	b.jitter.Reset()
	b.targetDelayMs = b.cfg.MinDelay.Milliseconds()
	b.holeActive = false
	b.holeSinceMs = 0
	b.evicted = nil
}

func (b *JitterBuffer) minKeyLocked() uint32 {
	var min uint32
	first := true
	for seq := range b.items {
		if first || seq < min {
			min = seq
			first = false
		}
	}
	return min
}
