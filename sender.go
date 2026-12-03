package homa

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

// SenderOptions configures a Sender.  Zero values select defaults.
type SenderOptions struct {
	// SegmentSize is the maximum payload bytes per data packet.
	// Default 4096.
	SegmentSize uint64

	// UnscheduledLimit is the number of leading message bytes the sender
	// may emit before it receives a grant.  Default 16 KiB, or one segment
	// if that is larger than a requested smaller limit.
	UnscheduledLimit uint64

	// DisableRevocation makes the sender ignore KindRevoke packets.  It is
	// useful only for experiments; normal receivers always revoke stalled
	// grant credit above SentThrough.
	DisableRevocation bool
}

func normalizeSenderOptions(in SenderOptions) SenderOptions {
	if in.SegmentSize == 0 {
		in.SegmentSize = 4096
	}
	if in.UnscheduledLimit == 0 {
		in.UnscheduledLimit = 16 * 1024
	}
	if in.UnscheduledLimit < in.SegmentSize {
		in.UnscheduledLimit = in.SegmentSize
	}
	return in
}

type grantChunk struct {
	start uint64
	end   uint64
	prio  int
}

type outMessage struct {
	id     MessageID
	data   []byte
	length uint64
	seq    uint64

	unschedLimit uint64
	unschedSent  uint64
	schedSent    uint64
	sentThrough  uint64

	grantedOffset uint64
	grants        []grantChunk

	retrans   spanSet
	retransPr int

	priority int
	done     bool
	zeroSent bool
}

// Sender is a grant-respecting Homa sender.
type Sender struct {
	mu   sync.Mutex
	opts SenderOptions

	msgs    map[MessageID]*outMessage
	order   []*outMessage
	nextSeq uint64
	stats   SenderStats
}

// NewSender returns a ready Sender.
func NewSender(opts SenderOptions) *Sender {
	return &Sender{opts: normalizeSenderOptions(opts), msgs: make(map[MessageID]*outMessage)}
}

// AddMessage queues a message and copies its payload.
func (s *Sender) AddMessage(id MessageID, data []byte) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	payload := make([]byte, len(data))
	copy(payload, data)
	return s.addMessage(id, payload, uint64(len(payload)))
}

// AddMessageSize queues a message whose payload is zero-filled.  It is
// useful for large synthetic workloads where payload content is irrelevant.
func (s *Sender) AddMessageSize(id MessageID, size uint64) error {
	if size > uint64(^uint(0)>>1) {
		return fmt.Errorf("homa: message too large")
	}
	data := make([]byte, int(size))
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.addMessage(id, data, size)
}

func (s *Sender) addMessage(id MessageID, data []byte, size uint64) error {
	if _, exists := s.msgs[id]; exists {
		return fmt.Errorf("homa: duplicate message id %d", id)
	}
	limit := s.opts.UnscheduledLimit
	if uint64(size) < limit {
		limit = uint64(size)
	}
	m := &outMessage{
		id:           id,
		data:         data,
		length:       size,
		seq:          s.nextSeq,
		unschedLimit: limit,
		schedSent:    limit,
	}
	s.nextSeq++
	if s.msgs == nil {
		s.msgs = make(map[MessageID]*outMessage)
	}
	s.msgs[id] = m
	s.order = append(s.order, m)
	s.stats.MessagesAdded++
	return nil
}

// HandlePacket applies a grant, resend request, revoke or completion notice
// from the receiver.
func (s *Sender) HandlePacket(p Packet, now time.Time) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if now.IsZero() {
		now = time.Now()
	}

	switch p.Kind {
	case KindGrant:
		m := s.msgs[p.MessageID]
		if m == nil {
			return fmt.Errorf("%w: %d", ErrUnknownMessage, p.MessageID)
		}
		end := p.Offset + p.Length
		if p.Offset > end {
			return fmt.Errorf("homa: grant offset overflow")
		}
		if end > m.length {
			end = m.length
		}
		if p.Offset >= end {
			return nil
		}
		m.addGrant(p.Offset, end, p.Priority)
		if p.Priority < m.priority {
			m.priority = p.Priority
		}
		s.stats.GrantsReceived++
		s.stats.GrantBytes += end - p.Offset
	case KindResend:
		m := s.msgs[p.MessageID]
		if m == nil {
			return fmt.Errorf("%w: %d", ErrUnknownMessage, p.MessageID)
		}
		limit := max64(m.sentThrough, m.grantedOffset)
		limit = max64(limit, m.unschedLimit)
		end := p.Offset + p.Length
		if end > m.length {
			end = m.length
		}
		if end > limit {
			end = limit
		}
		if p.Offset >= end {
			return nil
		}
		m.retrans.add(p.Offset, end)
		if p.Priority < m.retransPr || m.retrans.empty() {
			m.retransPr = p.Priority
		}
	case KindRevoke:
		m := s.msgs[p.MessageID]
		if m == nil {
			return fmt.Errorf("%w: %d", ErrUnknownMessage, p.MessageID)
		}
		s.stats.RevokesReceived++
		if s.opts.DisableRevocation {
			return nil
		}
		m.revoke(p.Offset)
	case KindDone:
		m := s.msgs[p.MessageID]
		if m == nil {
			return nil
		}
		if !m.done {
			m.done = true
			s.stats.MessagesCompleted++
		}
	case KindData:
		return fmt.Errorf("%w: data packet to sender", ErrUnexpectedPacket)
	default:
		return fmt.Errorf("%w: %d", ErrUnexpectedPacket, p.Kind)
	}
	return nil
}

func (m *outMessage) addGrant(start, end uint64, prio int) {
	if end <= start {
		return
	}
	m.grants = append(m.grants, grantChunk{start: start, end: end, prio: prio})
	sort.SliceStable(m.grants, func(i, j int) bool {
		return m.grants[i].start < m.grants[j].start
	})
	if end > m.grantedOffset {
		m.grantedOffset = end
	}
}

func (m *outMessage) revoke(cap uint64) {
	if cap >= m.grantedOffset {
		return
	}
	m.grantedOffset = cap
	m.retrans.subtract(cap, ^uint64(0))
	kept := m.grants[:0]
	for _, g := range m.grants {
		if g.start >= cap {
			continue
		}
		if g.end > cap {
			g.end = cap
		}
		if g.end > g.start {
			kept = append(kept, g)
		}
	}
	m.grants = kept
}

// grantedCovering returns the best-priority chunk covering off.  Grants are
// normally contiguous from the unscheduled frontier; retransmissions cover
// gaps separately.
func (m *outMessage) grantedCovering(off uint64) (grantChunk, bool) {
	var best grantChunk
	found := false
	for _, g := range m.grants {
		if g.end <= off {
			continue
		}
		if g.start > off {
			break
		}
		if !found || g.prio < best.prio {
			best = g
			found = true
		}
	}
	return best, found
}

func (m *outMessage) consumeGrant(off uint64) {
	kept := m.grants[:0]
	for _, g := range m.grants {
		if g.end <= off {
			continue
		}
		if g.start < off {
			g.start = off
		}
		if g.end > g.start {
			kept = append(kept, g)
		}
	}
	m.grants = kept
}

type senderCandidate struct {
	m      *outMessage
	kind   int // 0 retransmit, 1 unscheduled, 2 scheduled
	prio   int
	offset uint64
	end    uint64
}

// NextPackets emits at most max packets.  Retransmissions come first,
// then the best-priority available work.  Scheduled work is emitted only
// inside a grant and never at or beyond grantedOffset.
func (s *Sender) NextPackets(now time.Time, maxPackets int) []Packet {
	s.mu.Lock()
	defer s.mu.Unlock()
	if now.IsZero() {
		now = time.Now()
	}
	if maxPackets <= 0 {
		return nil
	}
	var out []Packet
	for len(out) < maxPackets {
		cand, ok := s.nextCandidate()
		if !ok {
			break
		}
		pkt := s.emit(cand, now)
		out = append(out, pkt)
	}
	return out
}

func (s *Sender) nextCandidate() (senderCandidate, bool) {
	var best senderCandidate
	found := false

	consider := func(c senderCandidate) {
		if !found || candidateLess(c, best) {
			best = c
			found = true
		}
	}

	for _, m := range s.order {
		if m.done {
			continue
		}
		// Retransmissions outrank ordinary data.
		if !m.retrans.empty() {
			sp := m.retrans.spans[0]
			consider(senderCandidate{
				m:      m,
				kind:   0,
				prio:   m.retransPr,
				offset: sp.lo,
				end:    sp.hi,
			})
			continue
		}
		if m.length == 0 {
			if !m.zeroSent {
				consider(senderCandidate{
					m:      m,
					kind:   1,
					prio:   m.priority,
					offset: 0,
					end:    0,
				})
			}
			continue
		}
		if m.unschedSent < m.unschedLimit {
			consider(senderCandidate{
				m:      m,
				kind:   1,
				prio:   m.priority,
				offset: m.unschedSent,
				end:    m.unschedLimit,
			})
			continue
		}
		if m.schedSent >= m.length {
			continue
		}
		g, ok := m.grantedCovering(m.schedSent)
		if !ok {
			continue
		}
		end := g.end
		if end > m.length {
			end = m.length
		}
		if end > m.grantedOffset {
			end = m.grantedOffset
		}
		if end <= m.schedSent {
			continue
		}
		consider(senderCandidate{
			m:      m,
			kind:   2,
			prio:   g.prio,
			offset: m.schedSent,
			end:    end,
		})
	}
	return best, found
}

func candidateLess(a, b senderCandidate) bool {
	if a.kind != b.kind {
		return a.kind < b.kind
	}
	if a.prio != b.prio {
		return a.prio < b.prio
	}
	// Prefer the message with less work left; this complements receiver
	// SRPT when several senders are drained by one scheduler.
	ar := a.m.length - a.m.unschedSent
	if a.kind == 2 {
		ar = a.m.length - a.m.schedSent
	}
	br := b.m.length - b.m.unschedSent
	if b.kind == 2 {
		br = b.m.length - b.m.schedSent
	}
	if ar != br {
		return ar < br
	}
	if a.m.seq != b.m.seq {
		return a.m.seq < b.m.seq
	}
	return a.m.id < b.m.id
}

func (s *Sender) emit(c senderCandidate, now time.Time) Packet {
	m := c.m
	seg := s.opts.SegmentSize
	n := uint64(seg)
	if c.end-c.offset < n {
		n = c.end - c.offset
	}
	pkt := Packet{
		Kind:              KindData,
		MessageID:         m.id,
		Offset:            c.offset,
		Length:            n,
		MessageLength:     m.length,
		UnscheduledOffset: m.unschedLimit,
		Priority:          c.prio,
	}
	if c.offset+n <= uint64(len(m.data)) {
		pkt.Data = m.data[c.offset : c.offset+n]
	}
	switch c.kind {
	case 0:
		pkt.Retransmit = true
		m.retrans.subtract(c.offset, c.offset+n)
		if m.retrans.empty() {
			m.retransPr = 0
		}
		s.stats.RetransmitPackets++
		s.stats.RetransmitBytes += n
	case 1:
		pkt.Unscheduled = true
		m.unschedSent += n
		if m.length == 0 {
			m.zeroSent = true
		}
		if c.offset+n > m.sentThrough {
			m.sentThrough = c.offset + n
		}
		s.stats.UnscheduledPackets++
		s.stats.UnscheduledBytes += n
	case 2:
		m.schedSent += n
		m.consumeGrant(m.schedSent)
		if c.offset+n > m.sentThrough {
			m.sentThrough = c.offset + n
		}
		s.stats.ScheduledPackets++
		s.stats.ScheduledBytes += n
	}
	pkt.SentThrough = m.sentThrough
	return pkt
}

// GrantedOffset returns the current upper bound on scheduled bytes for a
// message.  A sender never emits a scheduled packet at or beyond it.
func (s *Sender) GrantedOffset(id MessageID) (uint64, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	m := s.msgs[id]
	if m == nil {
		return 0, false
	}
	return m.grantedOffset, true
}

// Pending returns the number of messages not yet acknowledged complete.
func (s *Sender) Pending() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	n := 0
	for _, m := range s.order {
		if !m.done {
			n++
		}
	}
	return n
}

// Stats returns a copy of sender counters.
func (s *Sender) Stats() SenderStats {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.stats
}

// ResetStats zeroes the counters.  Live message state is untouched.
func (s *Sender) ResetStats() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.stats = SenderStats{}
}
