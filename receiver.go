package homa

import (
	"errors"
	"fmt"
	"sort"
	"sync"
	"time"
)

var (
	// ErrConflictingLength is returned when a data packet declares a
	// different total length than the already-known message.
	ErrConflictingLength = errors.New("homa: conflicting message length")
	// ErrPacketRange is returned for a data packet outside its message.
	ErrPacketRange = errors.New("homa: packet range outside message")
	// ErrUnexpectedPacket is returned when a receiver gets a packet kind it
	// does not consume.
	ErrUnexpectedPacket = errors.New("homa: unexpected packet kind")
	// ErrUnknownMessage is returned when a packet refers to an unknown message.
	ErrUnknownMessage = errors.New("homa: unknown message")
)

// ReceiverOptions configures a Receiver.  Zero values select defaults.
type ReceiverOptions struct {
	// SegmentSize is the grant and data quantum.  Default 4096 bytes.
	SegmentSize uint64

	// WindowBytes is the base bandwidth-delay product (bytes in flight).
	// If zero, BandwidthBytesPerSecond and RTT are used to derive it.  If
	// those are also zero, a 256 KiB window is used.
	WindowBytes uint64

	BandwidthBytesPerSecond float64
	RTT                     time.Duration

	// Overcommit multiplies WindowBytes to determine the total scheduled
	// grant window.  Values above 1 keep the link busy across RTT-sized
	// bubbles; values below 1 are clamped to 1.  Default 1.
	Overcommit float64

	// Priorities is the number of network priority tiers.  Ranked SRPT
	// messages are spread across these tiers; 0 is highest.  Default 8.
	Priorities int

	// BusyTimeout is how long a message with outstanding grants may be
	// silent before its unsent grant credit is reclaimed.  Default 2s.
	BusyTimeout time.Duration

	// ResumeAfter is how long a suspended message waits before receiving a
	// small probe grant that can restart it.  Default equals BusyTimeout.
	ResumeAfter time.Duration

	// ResendTimeout is how long the receiver waits without any new bytes
	// before asking the sender to repair holes it has already emitted.
	// Default 20ms, or four RTTs when RTT is known.
	ResendTimeout time.Duration

	// ProbeGrantBytes bounds the credit given to a resumed, still-silent
	// message.  Default one segment.
	ProbeGrantBytes uint64

	// MaxGrantPerMessage bounds one grant increment.  Zero means no bound.
	MaxGrantPerMessage uint64

	// DisableGrantRevocation keeps the sender's old grantedOffset when a
	// busy message is suspended.  By default the receiver revokes credit
	// above SentThrough so a genuinely dead sender cannot retain permission
	// to transmit stale grants later.
	DisableGrantRevocation bool

	// DisableDone suppresses KindDone packets on reassembly completion.
	DisableDone bool

	// DisableAutoSchedule stops HandlePacket from running Poll internally.
	// Callers that batch input packets can then call Poll/Schedule explicitly.
	DisableAutoSchedule bool
}

// ReceiverOptions are normalized onto Receiver.
func normalizeReceiverOptions(in ReceiverOptions) (ReceiverOptions, uint64) {
	if in.SegmentSize == 0 {
		in.SegmentSize = 4096
	}
	if in.Overcommit <= 0 {
		in.Overcommit = 1.0
	}
	if in.Overcommit < 1.0 {
		in.Overcommit = 1.0
	}
	if in.Priorities <= 0 {
		in.Priorities = 8
	}
	if in.Priorities > 64 {
		in.Priorities = 64
	}
	if in.BusyTimeout <= 0 {
		in.BusyTimeout = 2 * time.Second
	}
	if in.ResumeAfter <= 0 {
		in.ResumeAfter = in.BusyTimeout
	}
	if in.ResendTimeout <= 0 {
		if in.RTT > 0 {
			in.ResendTimeout = 4 * in.RTT
		} else {
			in.ResendTimeout = 20 * time.Millisecond
		}
	}
	if in.ProbeGrantBytes == 0 {
		in.ProbeGrantBytes = in.SegmentSize
	}

	base := in.WindowBytes
	if base == 0 && in.BandwidthBytesPerSecond > 0 && in.RTT > 0 {
		base = uint64(in.BandwidthBytesPerSecond * in.RTT.Seconds())
	}
	if base == 0 {
		base = 256 * 1024
	}
	target := uint64(float64(base) * in.Overcommit)
	if target < in.SegmentSize {
		target = in.SegmentSize
	}
	return in, target
}

// Outcome is returned by Receiver.HandlePacket.  Completed is non-nil when
// the packet finished a message.  Outbound contains grants, resend requests
// and revocations generated while handling the packet (unless auto
// scheduling is disabled).
type Outcome struct {
	Outbound  []Packet
	Completed *Message
}

type inMessage struct {
	id      MessageID
	length  uint64
	data    []byte
	created time.Time

	received       spanSet
	receivedBytes  uint64
	unscheduledOff uint64
	sentThrough    uint64

	grantedOffset uint64
	grantOut      spanSet
	priority      int

	lastActivity time.Time
	lastProgress time.Time
	lastGrant    time.Time
	lastResend   time.Time
	resendAsked  spanSet
	// outstandingSince starts the busy clock when a message transitions
	// from no outstanding credit to having credit.  Repeated grants while
	// a sender is silent must not postpone reclaim indefinitely.
	outstandingSince time.Time

	suspended bool
	probe     bool
	resumeAt  time.Time

	complete bool
}

func (m *inMessage) remaining() uint64 {
	if m.receivedBytes >= m.length {
		return 0
	}
	return m.length - m.receivedBytes
}

// Receiver reassembles incoming messages and schedules grants.
type Receiver struct {
	mu   sync.Mutex
	opts ReceiverOptions
	win  uint64

	msgs  map[MessageID]*inMessage
	order []*inMessage
	stats ReceiverStats
}

// NewReceiver returns a ready Receiver.
func NewReceiver(opts ReceiverOptions) *Receiver {
	o, win := normalizeReceiverOptions(opts)
	return &Receiver{
		opts: o,
		win:  win,
		msgs: make(map[MessageID]*inMessage),
	}
}

// WindowBytes returns the effective scheduled-grant window
// (overcommit * base BDP).
func (r *Receiver) WindowBytes() uint64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.win
}

// HandlePacket processes one inbound data packet.  Unless
// DisableAutoSchedule is set, it also runs receiver maintenance and grant
// scheduling and returns the resulting outbound packets.
func (r *Receiver) HandlePacket(p Packet, now time.Time) (Outcome, error) {
	if p.Kind != KindData {
		return Outcome{}, fmt.Errorf("%w: %d", ErrUnexpectedPacket, p.Kind)
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if now.IsZero() {
		now = time.Now()
	}

	completed, err := r.receiveData(p, now)
	if err != nil {
		return Outcome{}, err
	}

	out := Outcome{Completed: completed}
	if completed != nil && !r.opts.DisableDone {
		out.Outbound = append(out.Outbound, Packet{
			Kind:      KindDone,
			MessageID: completed.ID,
			Length:    completed.Length,
		})
	}
	if !r.opts.DisableAutoSchedule {
		out.Outbound = append(out.Outbound, r.maintenance(now)...)
		out.Outbound = append(out.Outbound, r.planGrants(now)...)
	}
	return out, nil
}

func (r *Receiver) receiveData(p Packet, now time.Time) (*Message, error) {
	segLen := uint64(len(p.Data))
	if segLen == 0 {
		segLen = p.Length
	}
	zeroMessage := segLen == 0 && p.MessageLength == 0
	if segLen == 0 {
		if !zeroMessage {
			return nil, fmt.Errorf("%w: zero-length data packet", ErrPacketRange)
		}
		if p.Offset != 0 {
			return nil, fmt.Errorf("%w: zero-length packet with nonzero offset", ErrPacketRange)
		}
	}
	if p.Offset > ^uint64(0)-segLen {
		return nil, fmt.Errorf("%w: offset overflow", ErrPacketRange)
	}
	end := p.Offset + segLen

	m := r.msgs[p.MessageID]
	if m == nil {
		length := p.MessageLength
		if length == 0 {
			length = end
		}
		if end > length {
			return nil, fmt.Errorf("%w: end %d length %d", ErrPacketRange, end, length)
		}
		m = &inMessage{
			id:             p.MessageID,
			length:         length,
			created:        now,
			lastActivity:   now,
			lastProgress:   now,
			lastResend:     now,
			unscheduledOff: p.UnscheduledOffset,
			sentThrough:    p.SentThrough,
			grantedOffset:  p.UnscheduledOffset,
		}
		if p.Unscheduled && end > m.unscheduledOff {
			m.unscheduledOff = end
		}
		if m.grantedOffset > m.length {
			m.grantedOffset = m.length
		}
		if len(p.Data) > 0 {
			m.data = make([]byte, length)
		}
		r.msgs[m.id] = m
		r.order = append(r.order, m)
		r.stats.MessagesStarted++
	} else {
		if p.MessageLength != 0 && p.MessageLength != m.length {
			return nil, fmt.Errorf("%w: have %d got %d", ErrConflictingLength, m.length, p.MessageLength)
		}
		if end > m.length {
			return nil, fmt.Errorf("%w: end %d length %d", ErrPacketRange, end, m.length)
		}
		if len(p.Data) > 0 && len(m.data) == 0 {
			m.data = make([]byte, m.length)
		}
	}

	r.stats.DataPackets++
	m.lastActivity = now
	if p.UnscheduledOffset > m.unscheduledOff {
		m.unscheduledOff = p.UnscheduledOffset
		if m.grantedOffset < m.unscheduledOff {
			m.grantedOffset = m.unscheduledOff
		}
	}
	if p.Unscheduled && end > m.unscheduledOff {
		m.unscheduledOff = end
	}
	if p.SentThrough > m.sentThrough {
		m.sentThrough = p.SentThrough
	}

	added := uint64(0)
	for _, gap := range m.received.gaps(p.Offset, end) {
		added += gap.hi - gap.lo
		if len(m.data) > 0 {
			rel := gap.lo - p.Offset
			if rel < uint64(len(p.Data)) {
				n := gap.hi - gap.lo
				if rel+n > uint64(len(p.Data)) {
					n = uint64(len(p.Data)) - rel
				}
				copy(m.data[gap.lo:gap.lo+n], p.Data[rel:rel+n])
			}
		}
	}
	if added > 0 {
		m.lastProgress = now
		m.suspended = false
		m.probe = false
		m.resumeAt = time.Time{}
	}
	m.received.add(p.Offset, end)
	m.grantOut.subtract(p.Offset, end)
	if m.grantOut.empty() {
		m.outstandingSince = time.Time{}
	}
	m.resendAsked.subtract(p.Offset, end)
	m.receivedBytes += added
	if segLen > added {
		r.stats.DuplicateBytes += segLen - added
	}

	if m.receivedBytes >= m.length && !m.complete {
		m.complete = true
		m.grantOut.clear()
		m.outstandingSince = time.Time{}
		r.stats.MessagesCompleted++
		msg := &Message{
			ID:         m.id,
			Length:     m.length,
			ReceivedAt: now,
		}
		if len(m.data) > 0 {
			msg.Data = make([]byte, len(m.data))
			copy(msg.Data, m.data)
		}
		return msg, nil
	}
	return nil, nil
}

// Poll runs timeouts (busy reclaim, loss repair, probe resume) and then
// returns all outbound grants, resend requests and revocations.  It is
// idempotent with respect to unchanged state.
func (r *Receiver) Poll(now time.Time) []Packet {
	r.mu.Lock()
	defer r.mu.Unlock()
	if now.IsZero() {
		now = time.Now()
	}
	out := r.maintenance(now)
	out = append(out, r.planGrants(now)...)
	return out
}

// Schedule is an alias for Poll.
func (r *Receiver) Schedule(now time.Time) []Packet {
	return r.Poll(now)
}

func (r *Receiver) maintenance(now time.Time) []Packet {
	var out []Packet
	for _, m := range r.order {
		if m.complete {
			continue
		}
		if m.suspended {
			if now.Before(m.resumeAt) {
				continue
			}
			// Give the message a tiny probing grant.  Data caused by it
			// clears probe immediately; if it stays silent it is reclaimed
			// again after another BusyTimeout.
			m.suspended = false
			m.probe = true
			m.lastActivity = now
		}
		if m.grantOut.size() > 0 {
			start := m.lastActivity
			if m.outstandingSince.After(start) {
				start = m.outstandingSince
			}
			if now.Sub(start) >= r.opts.BusyTimeout {
				out = append(out, r.reclaim(m, now)...)
				continue
			}
		}
		out = append(out, r.maybeResend(m, now)...)
	}
	return out
}

func (r *Receiver) reclaim(m *inMessage, now time.Time) []Packet {
	ghost := m.grantOut.size()
	oldCap := m.grantedOffset

	// Only credit the sender has not already emitted is safe to revoke.
	// Unscheduled bytes remain the sender's right even if it has not emitted
	// the whole declared prefix yet.
	newCap := max64(m.sentThrough, m.unscheduledOff)
	if newCap > oldCap {
		newCap = oldCap
	}
	if r.opts.DisableGrantRevocation {
		newCap = oldCap
	}
	m.grantOut.clear()
	m.outstandingSince = time.Time{}
	m.grantedOffset = newCap
	m.suspended = true
	m.probe = false
	m.resumeAt = now.Add(r.opts.ResumeAfter)
	m.lastActivity = now
	m.lastResend = now
	m.resendAsked.clear()

	r.stats.BusyReclaims++
	r.stats.ReclaimedGrantBytes += ghost

	var out []Packet
	if !r.opts.DisableGrantRevocation && newCap < oldCap {
		revoked := oldCap - newCap
		r.stats.RevokedGrantBytes += revoked
		out = append(out, Packet{
			Kind:      KindRevoke,
			MessageID: m.id,
			Offset:    newCap,
			Length:    revoked,
		})
	}
	return out
}

func (r *Receiver) maybeResend(m *inMessage, now time.Time) []Packet {
	if m.complete || now.Sub(m.lastProgress) < r.opts.ResendTimeout {
		return nil
	}
	if now.Sub(m.lastResend) < r.opts.ResendTimeout {
		return nil
	}
	horizon := max64(m.sentThrough, m.unscheduledOff)
	horizon = max64(horizon, m.grantedOffset)
	if horizon > m.length {
		horizon = m.length
	}
	if horizon == 0 {
		return nil
	}

	// Expire old outstanding requests so a lost retransmission is repaired
	// on the next timeout.
	m.resendAsked.clear()
	gaps := m.received.gaps(0, horizon)
	if len(gaps) == 0 {
		return nil
	}
	var out []Packet
	for _, g := range gaps {
		m.resendAsked.add(g.lo, g.hi)
		r.stats.ResendRequests++
		r.stats.ResendBytes += g.hi - g.lo
		out = append(out, Packet{
			Kind:      KindResend,
			MessageID: m.id,
			Offset:    g.lo,
			Length:    g.hi - g.lo,
			Priority:  0,
		})
	}
	m.lastResend = now
	return out
}

type rankedMessage struct {
	m    *inMessage
	tier int
}

func (r *Receiver) planGrants(now time.Time) []Packet {
	totalOut := uint64(0)
	var ranked []rankedMessage
	for _, m := range r.order {
		if m.complete {
			continue
		}
		totalOut += m.grantOut.size()
		if m.suspended {
			continue
		}
		ranked = append(ranked, rankedMessage{m: m})
	}
	r.stats.OutstandingGrantBytes = totalOut
	r.stats.SuspendedNow = 0
	for _, m := range r.order {
		if m.suspended && !m.complete {
			r.stats.SuspendedNow++
		}
	}
	if len(ranked) == 0 {
		return nil
	}
	if totalOut >= r.win {
		return nil
	}
	budget := r.win - totalOut
	levels := r.opts.Priorities

	sort.SliceStable(ranked, func(i, j int) bool {
		a, b := ranked[i].m, ranked[j].m
		ar, br := a.remaining(), b.remaining()
		if ar != br {
			return ar < br
		}
		// Ties keep arrival order, which is stable and avoids starvation
		// among equal-sized messages.
		return a.created.Before(b.created)
	})
	n := len(ranked)
	for i := range ranked {
		if n <= levels {
			ranked[i].tier = i
			if ranked[i].tier >= levels {
				ranked[i].tier = levels - 1
			}
		} else {
			ranked[i].tier = i * levels / n
			if ranked[i].tier >= levels {
				ranked[i].tier = levels - 1
			}
		}
		ranked[i].m.priority = ranked[i].tier
	}

	var out []Packet

	// Probe grants get a dedicated slice first so reclaim can never leave a
	// resumed sender permanently wedged, even while short messages are
	// saturating the SRPT queues.
	for _, rm := range ranked {
		m := rm.m
		if !m.probe || m.grantOut.size() > 0 {
			continue
		}
		incr, ok := r.grantIncrement(m, budget, r.opts.ProbeGrantBytes, true)
		if !ok {
			continue
		}
		out = append(out, r.issueGrant(m, incr, levels-1, now))
		budget -= incr
		if budget == 0 {
			break
		}
	}

	for _, rm := range ranked {
		m := rm.m
		if m.probe {
			continue
		}
		if budget == 0 {
			break
		}
		incr, ok := r.grantIncrement(m, budget, r.opts.MaxGrantPerMessage, false)
		if !ok {
			continue
		}
		out = append(out, r.issueGrant(m, incr, rm.tier, now))
		budget -= incr
	}
	return out
}

// grantIncrement returns a segment-aligned grant that does not exceed the
// message's ungranted bytes, the available budget, or maxIncr (unless
// maxIncr is zero).  A grant below one segment is accepted only when it
// finishes the message.
func (r *Receiver) grantIncrement(m *inMessage, budget, maxIncr uint64, probe bool) (uint64, bool) {
	if budget == 0 {
		return 0, false
	}
	start := m.grantedOffset
	if start < m.unscheduledOff {
		start = m.unscheduledOff
		m.grantedOffset = start
	}
	if start >= m.length {
		return 0, false
	}
	desired := m.length - start
	incr := budget
	if incr > desired {
		incr = desired
	}
	if maxIncr > 0 && incr > maxIncr {
		incr = maxIncr
	}
	seg := r.opts.SegmentSize
	finishes := incr == desired
	if !finishes && incr >= seg {
		incr -= incr % seg
	}
	if incr == 0 || (!finishes && incr < seg && !probe) {
		return 0, false
	}
	return incr, true
}

func (r *Receiver) issueGrant(m *inMessage, incr uint64, tier int, now time.Time) Packet {
	start := m.grantedOffset
	if start < m.unscheduledOff {
		start = m.unscheduledOff
	}
	m.grantedOffset = start + incr
	if m.grantOut.empty() {
		m.outstandingSince = now
	}
	m.grantOut.add(start, m.grantedOffset)
	m.lastGrant = now
	m.priority = tier
	r.stats.GrantsIssued++
	r.stats.GrantBytes += incr
	return Packet{
		Kind:          KindGrant,
		MessageID:     m.id,
		Offset:        start,
		Length:        incr,
		MessageLength: m.length,
		Priority:      tier,
	}
}

// Status returns a snapshot for a tracked message.
func (r *Receiver) Status(id MessageID) (MessageStatus, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	m := r.msgs[id]
	if m == nil {
		return MessageStatus{}, false
	}
	return MessageStatus{
		ID:                m.id,
		Length:            m.length,
		ReceivedBytes:     m.receivedBytes,
		RemainingBytes:    m.remaining(),
		UnscheduledOffset: m.unscheduledOff,
		SentThrough:       m.sentThrough,
		GrantedOffset:     m.grantedOffset,
		OutstandingGrant:  m.grantOut.size(),
		Priority:          m.priority,
		Suspended:         m.suspended,
		Probe:             m.probe,
		Complete:          m.complete,
		CreatedAt:         m.created,
		LastActivity:      m.lastActivity,
	}, true
}

// Stats returns a copy of receiver counters.  The outstanding gauge is
// computed from live grant state.
func (r *Receiver) Stats() ReceiverStats {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := r.stats
	var total uint64
	var susp uint64
	for _, m := range r.order {
		if m.complete {
			continue
		}
		total += m.grantOut.size()
		if m.suspended {
			susp++
		}
	}
	out.OutstandingGrantBytes = total
	out.SuspendedNow = susp
	return out
}
