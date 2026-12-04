// Package ipreasm implements an RFC 815 (IPv4) and RFC 8200 (IPv6) IP
// fragment reassembly engine using only the Go standard library.
//
// The engine keeps one bounded reassembly queue per reassembly key, tracks
// every queue with an RFC 815 style ordered, non-overlapping hole list,
// applies configurable overlap adjudication policies and supports LRU memory
// eviction plus timeout-based reclamation with ICMP time-exceeded events.
package ipreasm

import (
	"container/list"
	"errors"
	"net/netip"
	"sync"
	"time"
)

// Family selects the IPv4 or IPv6 reassembly rules.
type Family uint8

const (
	IPv4 Family = 4
	IPv6 Family = 6
)

// Policy selects how overlapping fragment byte ranges are adjudicated.
type Policy uint8

const (
	// PolicyFirstWins implements the RFC 815 / Linux semantics: bytes already
	// received are retained and later overlapping bytes are discarded.
	PolicyFirstWins Policy = iota

	// PolicyLastWins implements the BSD semantics: later overlapping bytes
	// overwrite previously received bytes.
	PolicyLastWins

	// PolicyRFC5722 implements the strict security mode: any byte-level overlap
	// drops the entire reassembly queue immediately.
	PolicyRFC5722
)

// Sentinel errors returned by the engine. Callers can use errors.Is.
var (
	// ErrInvalidFragment is returned for structurally invalid input.
	ErrInvalidFragment = errors.New("ipreasm: invalid fragment")

	// ErrOffsetOverflow is returned when offset+payload (plus the IPv4 header
	// length, where applicable) exceeds 65535 bytes.
	ErrOffsetOverflow = errors.New("ipreasm: fragment range exceeds the 65535 byte datagram bound")

	// ErrUnalignedOffset is returned when a non-first fragment offset is not a
	// multiple of 8 bytes.
	ErrUnalignedOffset = errors.New("ipreasm: fragment offset is not a multiple of 8 bytes")

	// ErrBadAlignment is returned when a non-final (MF=1) fragment payload is
	// not a multiple of 8 bytes.
	ErrBadAlignment = errors.New("ipreasm: non-final fragment payload length is not a multiple of 8 bytes")

	// ErrFragmentTooSmall is returned when a non-first fragment is smaller than
	// Config.MinFragmentSize.
	ErrFragmentTooSmall = errors.New("ipreasm: non-first fragment smaller than the minimum fragment size")

	// ErrConflictingFinal is returned when a second MF=0 fragment establishes a
	// different total length. The queue is dropped.
	ErrConflictingFinal = errors.New("ipreasm: conflicting final fragment length; reassembly queue dropped")

	// ErrBeyondTotal is returned when a fragment extends past the total length
	// established by an already received MF=0 fragment. The queue is dropped.
	ErrBeyondTotal = errors.New("ipreasm: fragment extends beyond the final fragment total length; reassembly queue dropped")

	// ErrOverlapDropped is returned under PolicyRFC5722 when any byte overlap
	// is detected. The whole reassembly queue is dropped per RFC 5722.
	ErrOverlapDropped = errors.New("ipreasm: overlapping fragment rejected under RFC 5722; reassembly queue dropped")

	// ErrQueueFragmentLimit is returned when a queue reaches
	// Config.MaxFragmentsPerQueue. The queue is dropped.
	ErrQueueFragmentLimit = errors.New("ipreasm: per-queue fragment limit reached; reassembly queue dropped")

	// ErrMemoryLimit is returned when a single fragment cannot fit even after
	// every other queue has been evicted.
	ErrMemoryLimit = errors.New("ipreasm: fragment exceeds the configured global memory limit")
)

// Key is the reassembly key.
//
// For IPv4 it is the four-tuple (SrcIP, DstIP, Protocol, Identification).
// For IPv6 RFC 8200 it is (SrcIP, DstIP, FragmentID); Protocol must be left
// zero and the upper-layer protocol is carried in Fragment.NextHeader.
type Key struct {
	Family   Family
	Src      netip.Addr
	Dst      netip.Addr
	Protocol uint8
	ID       uint32
}

// Fragment is one received IP fragment expressed in byte units.
type Fragment struct {
	// Key identifies the reassembly queue.
	Key Key

	// Offset is the payload offset relative to the original datagram, in bytes.
	Offset int

	// MoreFragments is the MF flag.
	MoreFragments bool

	// Payload is the fragment payload. It is copied by the engine.
	Payload []byte

	// HeaderLen is the IPv4 internet header length (IHL*4) so the engine can
	// enforce header-inclusive 65535 byte bounds. Ignored for IPv6.
	HeaderLen int

	// NextHeader carries the upper-layer protocol for IPv6 fragments (the Next
	// Header field of the Fragment extension header). Ignored for IPv4.
	NextHeader uint8

	// ReceivedAt optionally overrides the arrival timestamp. The zero value
	// makes the engine use Config.Now.
	ReceivedAt time.Time
}

// Config controls engine bounds and policies. Zero fields are replaced with
// safe defaults by NewEngine.
type Config struct {
	// OverlapPolicy selects First-Wins, Last-Wins or RFC 5722 strict mode.
	OverlapPolicy Policy

	// MaxMemory bounds the total payload bytes cached across all queues.
	// Default: 64 MiB.
	MaxMemory int

	// MaxFragmentsPerQueue bounds the number of fragments stored in a single
	// reassembly queue. Default: 64.
	MaxFragmentsPerQueue int

	// ReassemblyTimeout is the lifetime of a queue measured from the arrival of
	// its first fragment. Default: 30s.
	ReassemblyTimeout time.Duration

	// MinFragmentSize is the minimum payload length for any non-first
	// (offset > 0) fragment. Set to 0 to disable. Default: 8 bytes.
	MinFragmentSize int

	// Now is the clock used by the engine. Default: time.Now.
	Now func() time.Time
}

// DefaultConfig returns the conservative default configuration.
func DefaultConfig() Config {
	return Config{
		OverlapPolicy:        PolicyFirstWins,
		MaxMemory:            64 << 20,
		MaxFragmentsPerQueue: 64,
		ReassemblyTimeout:    30 * time.Second,
		MinFragmentSize:      8,
		Now:                  time.Now,
	}
}

// Datagram is a fully reassembled IP datagram.
type Datagram struct {
	Key         Key
	Protocol    uint8
	Payload     []byte
	CompletedAt time.Time
}

// TimeoutEvent represents an ICMP Time Exceeded (Fragment Reassembly Time
// Exceeded) notification generated for an expired reassembly queue.
type TimeoutEvent struct {
	Key      Key
	Family   Family
	Protocol uint8

	// At is the time the queue expired.
	At time.Time

	// ICMPWarrant is true only when an offset-0 fragment was received, which is
	// the precondition for emitting an ICMP time-exceeded message.
	ICMPWarrant bool

	// OriginalDatagramPrefix is a copy of the leading payload bytes of the
	// offset-0 fragment (capped at 1280 bytes), suitable for quoting in the
	// ICMP message. Nil when no offset-0 fragment was received.
	OriginalDatagramPrefix []byte

	// ReceivedFragments is the number of fragments held when the queue expired.
	ReceivedFragments int
}

// Stats is a point-in-time snapshot of engine counters.
type Stats struct {
	ActiveQueues  int
	MemoryUsed    int
	Completed     uint64
	Timeouts      uint64
	LRUEvictions  uint64
	OverlapDrops  uint64
	SecurityDrops uint64
}

// Engine is a goroutine-safe, bounded IP fragment reassembly engine.
type Engine struct {
	cfg Config

	mu     sync.Mutex
	queues map[Key]*list.Element
	lru    *list.List

	memUsed int

	completed     uint64
	timeouts      uint64
	lruEvictions  uint64
	overlapDrops  uint64
	securityDrops uint64

	lastSweep time.Time
}

// NewEngine constructs an engine with the supplied configuration. Any zero
// field is replaced with the corresponding DefaultConfig value.
func NewEngine(cfg Config) *Engine {
	def := DefaultConfig()
	if cfg.MaxMemory <= 0 {
		cfg.MaxMemory = def.MaxMemory
	}
	if cfg.MaxFragmentsPerQueue <= 0 {
		cfg.MaxFragmentsPerQueue = def.MaxFragmentsPerQueue
	}
	if cfg.ReassemblyTimeout <= 0 {
		cfg.ReassemblyTimeout = def.ReassemblyTimeout
	}
	if cfg.MinFragmentSize < 0 {
		cfg.MinFragmentSize = def.MinFragmentSize
	}
	if cfg.Now == nil {
		cfg.Now = def.Now
	}
	return &Engine{
		cfg:    cfg,
		queues: make(map[Key]*list.Element),
		lru:    list.New(),
	}
}

// hole is an inclusive byte range [first, last] still missing from a queue.
type hole struct {
	first int
	last  int
}

// interval is a half-open covered byte range [start, end).
type interval struct {
	start int
	end   int
}

type storedFragment struct {
	offset int
	data   []byte
	more   bool
	at     time.Time
}

type queue struct {
	key        Key
	nextHeader uint8

	holes   []hole
	covered []interval

	fragments    []*storedFragment
	payloadBytes int

	total   int
	written bitmap

	firstSeen time.Time
	lastSeen  time.Time

	hasFirst bool
	prefix   []byte

	elem *list.Element
}

const maxDatagramBytes = 65535
const maxQuotedPrefix = 1280

// Process validates and ingests one fragment. It returns a non-nil Datagram
// when the fragment completes reassembly, or nil while the queue is still
// incomplete. Security and validation failures return an error and drop the
// affected queue where indicated.
func (e *Engine) Process(frag Fragment) (*Datagram, error) {
	if frag.Key.Family != IPv4 && frag.Key.Family != IPv6 {
		return nil, ErrInvalidFragment
	}
	if frag.Offset < 0 || frag.HeaderLen < 0 {
		return nil, ErrInvalidFragment
	}

	now := frag.ReceivedAt
	if now.IsZero() {
		now = e.cfg.Now()
	}

	off := frag.Offset
	n := len(frag.Payload)
	end := off + n
	if end < off || end > maxDatagramBytes {
		return nil, ErrOffsetOverflow
	}
	if off > 0 && off%8 != 0 {
		return nil, ErrUnalignedOffset
	}
	if frag.MoreFragments && n%8 != 0 {
		return nil, ErrBadAlignment
	}
	if frag.Key.Family == IPv4 && end+frag.HeaderLen > maxDatagramBytes {
		return nil, ErrOffsetOverflow
	}
	if off > 0 && e.cfg.MinFragmentSize > 0 && n < e.cfg.MinFragmentSize {
		return nil, ErrFragmentTooSmall
	}

	e.mu.Lock()
	defer e.mu.Unlock()

	if now.Sub(e.lastSweep) >= time.Second {
		e.sweepLocked(now)
	}

	for e.memUsed+n > e.cfg.MaxMemory {
		if e.lru.Len() == 0 {
			return nil, ErrMemoryLimit
		}
		e.evictOldestLocked()
	}

	var qd *queue
	if el, ok := e.queues[frag.Key]; ok {
		qd = el.Value.(*queue)
	} else {
		qd = &queue{
			key:       frag.Key,
			total:     -1,
			holes:     []hole{{first: 0, last: maxDatagramBytes}},
			firstSeen: now,
		}
		qd.elem = e.lru.PushBack(qd)
		e.queues[frag.Key] = qd.elem
	}
	e.lru.MoveToBack(qd.elem)
	qd.lastSeen = now

	if len(qd.fragments) >= e.cfg.MaxFragmentsPerQueue {
		e.removeQueueLocked(qd)
		e.securityDrops++
		return nil, ErrQueueFragmentLimit
	}

	if e.cfg.OverlapPolicy == PolicyRFC5722 && n > 0 && intervalsOverlap(qd.covered, off, end) {
		e.removeQueueLocked(qd)
		e.overlapDrops++
		e.securityDrops++
		return nil, ErrOverlapDropped
	}

	if qd.total >= 0 {
		if !frag.MoreFragments && end != qd.total {
			e.removeQueueLocked(qd)
			e.securityDrops++
			return nil, ErrConflictingFinal
		}
		if end > qd.total {
			e.removeQueueLocked(qd)
			e.securityDrops++
			return nil, ErrBeyondTotal
		}
	}

	data := make([]byte, n)
	copy(data, frag.Payload)
	qd.fragments = append(qd.fragments, &storedFragment{
		offset: off,
		data:   data,
		more:   frag.MoreFragments,
		at:     now,
	})
	e.memUsed += n
	qd.payloadBytes += n

	if off == 0 {
		qd.hasFirst = true
		if qd.prefix == nil {
			c := n
			if c > maxQuotedPrefix {
				c = maxQuotedPrefix
			}
			qd.prefix = append([]byte(nil), data[:c]...)
		}
	}
	if frag.Key.Family == IPv6 {
		qd.nextHeader = frag.NextHeader
	}

	if !frag.MoreFragments {
		if qd.total < 0 {
			qd.total = end
			qd.holes = trimHoles(qd.holes, end)
			qd.written = bitmapFor(end)
		}
	}
	if n > 0 {
		qd.holes = fillHoles(qd.holes, off, end-1)
		qd.covered = mergeInsert(qd.covered, off, end)
	}

	if qd.total >= 0 && len(qd.holes) == 0 {
		return e.assembleLocked(qd, now), nil
	}
	return nil, nil
}

// Sweep removes queues older than Config.ReassemblyTimeout and returns one
// TimeoutEvent per expired queue. Events with ICMPWarrant=false must not be
// turned into ICMP notifications by the caller.
func (e *Engine) Sweep() []TimeoutEvent {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.sweepLocked(e.cfg.Now())
}

func (e *Engine) sweepLocked(now time.Time) []TimeoutEvent {
	e.lastSweep = now
	deadline := now.Add(-e.cfg.ReassemblyTimeout)
	var events []TimeoutEvent
	for el := e.lru.Front(); el != nil; {
		qd := el.Value.(*queue)
		next := el.Next()
		if qd.firstSeen.After(deadline) {
			el = next
			continue
		}
		events = append(events, e.expireLocked(qd, now))
		el = next
	}
	if len(events) > 0 {
		e.timeouts += uint64(len(events))
	}
	return events
}

func (e *Engine) expireLocked(qd *queue, now time.Time) TimeoutEvent {
	ev := TimeoutEvent{
		Key:               qd.key,
		Family:            qd.key.Family,
		Protocol:          e.protocolOf(qd),
		At:                now,
		ICMPWarrant:       qd.hasFirst,
		ReceivedFragments: len(qd.fragments),
	}
	if qd.hasFirst {
		ev.OriginalDatagramPrefix = append([]byte(nil), qd.prefix...)
	}
	e.removeQueueLocked(qd)
	return ev
}

func (e *Engine) protocolOf(qd *queue) uint8 {
	if qd.key.Family == IPv6 {
		return qd.nextHeader
	}
	return qd.key.Protocol
}

func (e *Engine) evictOldestLocked() {
	front := e.lru.Front()
	if front == nil {
		return
	}
	e.removeQueueLocked(front.Value.(*queue))
	e.lruEvictions++
}

func (e *Engine) removeQueueLocked(qd *queue) {
	delete(e.queues, qd.key)
	e.lru.Remove(qd.elem)
	e.memUsed -= qd.payloadBytes
	if e.memUsed < 0 {
		e.memUsed = 0
	}
}

func (e *Engine) assembleLocked(qd *queue, now time.Time) *Datagram {
	buf := make([]byte, qd.total)
	for _, sf := range qd.fragments {
		n := len(sf.data)
		if n == 0 {
			continue
		}
		switch e.cfg.OverlapPolicy {
		case PolicyLastWins:
			copy(buf[sf.offset:sf.offset+n], sf.data)
		default: // PolicyFirstWins and PolicyRFC5722 (the latter never overlaps)
			writeFirstWins(buf, qd.written, sf.offset, sf.data)
		}
	}
	dg := &Datagram{
		Key:         qd.key,
		Protocol:    e.protocolOf(qd),
		Payload:     buf,
		CompletedAt: now,
	}
	e.removeQueueLocked(qd)
	e.completed++
	return dg
}

// Stats returns a point-in-time snapshot of engine counters and usage.
func (e *Engine) Stats() Stats {
	e.mu.Lock()
	defer e.mu.Unlock()
	return Stats{
		ActiveQueues:  e.lru.Len(),
		MemoryUsed:    e.memUsed,
		Completed:     e.completed,
		Timeouts:      e.timeouts,
		LRUEvictions:  e.lruEvictions,
		OverlapDrops:  e.overlapDrops,
		SecurityDrops: e.securityDrops,
	}
}

// writeFirstWins stores only bytes whose destination has not previously been
// written, implementing RFC 815 / Linux first-wins overlap semantics. The
// bitmap records every byte already written across the whole queue.
func writeFirstWins(buf []byte, written bitmap, off int, data []byte) {
	for i, b := range data {
		pos := off + i
		if pos >= len(buf) || written.has(pos) {
			continue
		}
		buf[pos] = b
		written.set(pos)
	}
}

type bitmap []uint64

func bitmapFor(n int) bitmap {
	return make(bitmap, (n+63)/64)
}

func (b bitmap) has(pos int) bool {
	return b[pos>>6]&(1<<(uint(pos)&63)) != 0
}

func (b bitmap) set(pos int) {
	b[pos>>6] |= 1 << (uint(pos) & 63)
}

// fillHoles removes the inclusive byte range [first, last] from the ordered,
// non-overlapping hole list, splitting or shrinking holes as required.
func fillHoles(holes []hole, first, last int) []hole {
	out := holes[:0]
	for _, h := range holes {
		if last < h.first || first > h.last {
			out = append(out, h)
			continue
		}
		if first > h.first {
			out = append(out, hole{first: h.first, last: first - 1})
		}
		if last < h.last {
			out = append(out, hole{first: last + 1, last: h.last})
		}
	}
	return out
}

// trimHoles discards every hole byte at or beyond total, matching the datagram
// length established by the MF=0 final fragment.
func trimHoles(holes []hole, total int) []hole {
	out := holes[:0]
	for _, h := range holes {
		if h.first >= total {
			continue
		}
		if h.last >= total {
			h.last = total - 1
		}
		out = append(out, h)
	}
	return out
}

// intervalsOverlap reports whether the half-open range [start, end) shares any
// byte with the ordered, disjoint covered intervals.
func intervalsOverlap(covered []interval, start, end int) bool {
	for _, iv := range covered {
		if start < iv.end && iv.start < end {
			return true
		}
	}
	return false
}

// mergeInsert inserts [start, end) into the ordered, disjoint covered interval
// list, coalescing with any adjacent or overlapping intervals.
func mergeInsert(covered []interval, start, end int) []interval {
	pos := 0
	for pos < len(covered) && covered[pos].end < start {
		pos++
	}
	out := append(covered[:pos:pos], interval{start: start, end: end})
	for pos < len(covered) {
		iv := covered[pos]
		last := &out[len(out)-1]
		if iv.start > last.end {
			out = append(out, covered[pos:]...)
			break
		}
		if iv.start < last.start {
			last.start = iv.start
		}
		if iv.end > last.end {
			last.end = iv.end
		}
		pos++
	}
	return out
}
