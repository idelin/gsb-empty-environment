package rtp

import (
	"sort"
	"sync"
	"time"
)

// NackGeneratorConfig tunes the RFC 4585 Generic NACK state machine.
type NackGeneratorConfig struct {
	// MaxRetries is the maximum number of NACK requests sent for one
	// missing sequence, including the first request. Zero defaults to 5.
	MaxRetries int
	// RTT is the estimated round-trip time used as the default resend
	// interval. Zero defaults to 20ms.
	RTT time.Duration
	// ResendInterval is the minimum spacing between repeated NACKs for the
	// same sequence. Zero defaults to RTT.
	ResendInterval time.Duration
	// MaxPending bounds the number of tracked missing sequences. Zero
	// defaults to 2048. When full, the oldest (lowest extended sequence)
	// pending entry is evicted.
	MaxPending int
	// MaxEntries limits the number of FCI entries emitted in one NACK
	// message. Zero defaults to 128.
	MaxEntries int
}

func (c NackGeneratorConfig) withDefaults() NackGeneratorConfig {
	if c.MaxRetries <= 0 {
		c.MaxRetries = 5
	}
	if c.RTT <= 0 {
		c.RTT = 20 * time.Millisecond
	}
	if c.ResendInterval <= 0 {
		c.ResendInterval = c.RTT
	}
	if c.MaxPending <= 0 {
		c.MaxPending = 2048
	}
	if c.MaxEntries <= 0 {
		c.MaxEntries = 128
	}
	return c
}

type pendingNack struct {
	sendCount  int
	lastSentMs int64
}

// NackGenerator tracks missing RTP sequence numbers for one media source and
// produces compact RFC 4585 Generic NACK messages. It is safe for concurrent
// use.
//
// Sequences are tracked as 32-bit extended sequence numbers (the high bits
// come from the RFC 3550 cycle counter), so the 65535 -> 0 wrap is handled
// transparently when packing PID/BLP.
type NackGenerator struct {
	mu  sync.Mutex
	cfg NackGeneratorConfig

	pending map[uint32]*pendingNack

	watermark    uint32
	hasWatermark bool

	// Observability counters.
	NackMessages     int64
	EntriesEmitted   int64
	SequencesCleared int64
	WatermarkCleared int64
	RetriesExhausted int64
	Evicted          int64
}

// NewNackGenerator creates a generator with the given configuration (zero
// fields are replaced by defaults).
func NewNackGenerator(cfg NackGeneratorConfig) *NackGenerator {
	return &NackGenerator{
		cfg:     cfg.withDefaults(),
		pending: make(map[uint32]*pendingNack),
	}
}

// Config returns the resolved configuration.
func (g *NackGenerator) Config() NackGeneratorConfig {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.cfg
}

// AddMissing registers one or more missing extended sequence numbers. New
// sequences below the current playout watermark are ignored.
func (g *NackGenerator) AddMissing(seqs ...uint32) {
	g.mu.Lock()
	defer g.mu.Unlock()
	for _, seq := range seqs {
		if g.hasWatermark && seq < g.watermark {
			continue
		}
		if _, ok := g.pending[seq]; ok {
			continue
		}
		if len(g.pending) >= g.cfg.MaxPending {
			g.evictOldestLocked()
		}
		g.pending[seq] = &pendingNack{}
	}
}

// OnPacketReceived notifies the generator that seq arrived (an original or a
// late retransmission). The sequence is removed from the pending set.
func (g *NackGenerator) OnPacketReceived(seq uint32) {
	g.mu.Lock()
	defer g.mu.Unlock()
	if _, ok := g.pending[seq]; ok {
		delete(g.pending, seq)
		g.SequencesCleared++
	}
}

// SetPlayoutWatermark advances the playout watermark to wm: every pending
// sequence strictly below wm is abandoned and removed (the playout buffer has
// advanced past it).
func (g *NackGenerator) SetPlayoutWatermark(wm uint32) {
	g.mu.Lock()
	defer g.mu.Unlock()
	g.watermark = wm
	g.hasWatermark = true
	for seq := range g.pending {
		if seq < wm {
			delete(g.pending, seq)
			g.WatermarkCleared++
		}
	}
}

// Watermark returns the current playout watermark.
func (g *NackGenerator) Watermark() uint32 {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.watermark
}

// PendingCount returns the number of sequences still awaiting repair.
func (g *NackGenerator) PendingCount() int {
	g.mu.Lock()
	defer g.mu.Unlock()
	return len(g.pending)
}

// Missing returns the sorted pending extended sequence numbers.
func (g *NackGenerator) Missing() []uint32 {
	g.mu.Lock()
	defer g.mu.Unlock()
	out := make([]uint32, 0, len(g.pending))
	for seq := range g.pending {
		out = append(out, seq)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// MissingRanges returns the pending sequences merged into contiguous
// intervals [start, end] (inclusive) in ascending order.
func (g *NackGenerator) MissingRanges() [][2]uint32 {
	seqs := g.Missing()
	if len(seqs) == 0 {
		return nil
	}
	var ranges [][2]uint32
	start, end := seqs[0], seqs[0]
	for _, seq := range seqs[1:] {
		if seq == end+1 {
			end = seq
			continue
		}
		ranges = append(ranges, [2]uint32{start, end})
		start, end = seq, seq
	}
	ranges = append(ranges, [2]uint32{start, end})
	return ranges
}

// GenerateNACK builds a Generic NACK for the sequences that are due at
// nowMs (milliseconds). A sequence is due when it has never been requested
// or when at least ResendInterval has elapsed since its last request and its
// retry count is below MaxRetries. Due sequences are packed into PID/BLP
// entries (17 positions per entry). State for emitted sequences is updated;
// sequences that exhausted MaxRetries are pruned. It returns nil when there
// is nothing due.
func (g *NackGenerator) GenerateNACK(nowMs int64, senderSSRC, mediaSSRC uint32) *GenericNack {
	g.mu.Lock()
	defer g.mu.Unlock()

	intervalMs := int64(g.cfg.ResendInterval / time.Millisecond)
	due := make([]uint32, 0)
	for seq, p := range g.pending {
		if p.sendCount >= g.cfg.MaxRetries {
			delete(g.pending, seq)
			g.RetriesExhausted++
			continue
		}
		if p.sendCount == 0 || nowMs-p.lastSentMs >= intervalMs {
			due = append(due, seq)
		}
	}
	if len(due) == 0 {
		return nil
	}
	sort.Slice(due, func(i, j int) bool { return due[i] < due[j] })

	groups := groupExtendedSequences(due)
	if len(groups) > g.cfg.MaxEntries {
		groups = groups[:g.cfg.MaxEntries]
	}
	entries := make([]NackEntry, 0, len(groups))
	for _, group := range groups {
		entries = append(entries, GroupNackEntries(group)[0])
		for _, seq := range group {
			p := g.pending[seq]
			if p == nil {
				continue // was pruned concurrently? (same lock, defensive)
			}
			p.sendCount++
			p.lastSentMs = nowMs
		}
	}
	g.NackMessages++
	g.EntriesEmitted += int64(len(entries))
	return &GenericNack{SenderSSRC: senderSSRC, MediaSSRC: mediaSSRC, Entries: entries}
}

// GenerateNACKRTCP is a convenience wrapper that generates the NACK and
// marshals it to RTCP wire bytes. It returns nil, nil when no NACK is due.
func (g *NackGenerator) GenerateNACKRTCP(nowMs int64, senderSSRC, mediaSSRC uint32) ([]byte, error) {
	nack := g.GenerateNACK(nowMs, senderSSRC, mediaSSRC)
	if nack == nil {
		return nil, nil
	}
	return nack.Marshal()
}

func (g *NackGenerator) evictOldestLocked() {
	var oldest uint32
	first := true
	for seq := range g.pending {
		if first || seq < oldest {
			oldest = seq
			first = false
		}
	}
	delete(g.pending, oldest)
	g.Evicted++
}

// groupExtendedSequences partitions sorted extended sequence numbers into
// groups that fit one PID/BLP window: a group starts at its lowest sequence
// and closes before any sequence at offset greater than 16.
func groupExtendedSequences(missing []uint32) [][]uint32 {
	if len(missing) == 0 {
		return nil
	}
	groups := make([][]uint32, 0, (len(missing)+16)/17)
	i := 0
	for i < len(missing) {
		pidExt := missing[i]
		j := i + 1
		for j < len(missing) && missing[j]-pidExt <= 16 {
			j++
		}
		group := make([]uint32, 0, j-i)
		group = append(group, missing[i:j]...)
		groups = append(groups, group)
		i = j
	}
	return groups
}
