// Package netsim provides a deterministic, clock-driven network simulator used
// to exercise the QUIC loss detector and the BBRv2 controller end to end.
//
// The simulator has no goroutines and no wall-clock reads: every event is
// scheduled on a discrete-event queue and processed in strict time order, so
// a given scenario always produces byte-identical results.
package netsim

import (
	"sort"

	"prescreen.local/ps-b942e73690/clock"
	"prescreen.local/ps-b942e73690/quic"
)

// Direction selects which way a packet travels.
type Direction int

const (
	// DataFlow is sender -> receiver (carries the data packets under test).
	DataFlow Direction = iota
	// AckFlow is receiver -> sender (carries ACK frames).
	AckFlow
)

// Packet is one simulated datagram.
type Packet struct {
	Space    quic.Space
	Number   uint64
	Size     int
	SentAt   clock.Time
	ArriveAt clock.Time
	ECNCE    bool
	Dropped  bool
}

// Link models a unidirectional path with a fixed base delay, optional random
// loss, reordering and ECN marking.
type Link struct {
	BaseDelay clock.Duration
	// Jitter is added deterministically via the scenario's reorder window
	// rather than a random source; ReorderWindow delays a subset of packets.
	ReorderWindow clock.Duration
	// LossRate is expressed as numerator/denominator; packet n is dropped
	// when n % Den < Num, which is fully deterministic.
	LossNum, LossDen int
	// ECNNum/ECNDen mark CE deterministically with the same modular rule.
	ECNNum, ECNDen int
	counterData    int
	counterAck     int
}

// Schedule computes the arrival event for a packet, applying loss, reorder
// and ECN marking. A dropped packet is returned with Dropped set and never
// scheduled on the event queue.
func (l *Link) schedule(p *Packet, dir Direction) *Packet {
	counter := &l.counterData
	if dir == AckFlow {
		counter = &l.counterAck
	}
	idx := *counter
	*counter++
	if l.LossDen > 0 && idx%l.LossDen < l.LossNum {
		p.Dropped = true
		return p
	}
	p.ArriveAt = p.SentAt.Add(l.BaseDelay)
	// Deterministic reordering: every 5th packet is held back by the window,
	// so later packets can overtake it.
	if l.ReorderWindow > 0 && idx%11 == 10 {
		p.ArriveAt = p.ArriveAt.Add(l.ReorderWindow)
	}
	if l.ECNDen > 0 && idx%l.ECNDen < l.ECNNum {
		p.ECNCE = true
	}
	return p
}

// timedEvent is one entry of the discrete-event queue.
type timedEvent struct {
	at  clock.Time
	seq int
	run func(now clock.Time)
}

// Simulator is the top-level deterministic harness: it owns one sender-side
// QUIC handler, a receiver that synthesizes ACK frames, and the two links.
type Simulator struct {
	clk      *clock.ManualClock
	handler  *quic.Handler
	dataLink *Link
	ackLink  *Link
	events   []timedEvent
	eventSeq int
	now      clock.Time

	// Receiver state.
	recvSeen        map[quic.Space]map[uint64]bool
	recvCE          map[quic.Space]uint64
	recvECT0        map[quic.Space]uint64
	largestReceived map[quic.Space]uint64

	// Observed outcomes.
	AckedPackets  int
	LostPackets   int
	PTOfired      int
	DataSent      int
	DataDelivered int
}

// NewSimulator wires a handler and two links to a fresh simulator.
func NewSimulator(h *quic.Handler, c *clock.ManualClock, data, ack *Link) *Simulator {
	s := &Simulator{
		clk:             c,
		handler:         h,
		dataLink:        data,
		ackLink:         ack,
		recvSeen:        map[quic.Space]map[uint64]bool{},
		recvCE:          map[quic.Space]uint64{},
		recvECT0:        map[quic.Space]uint64{},
		largestReceived: map[quic.Space]uint64{},
	}
	h.OnLost = func(now clock.Time, p *quic.SentPacket, sp quic.Space) {
		s.LostPackets++
	}
	h.OnAcked = func(now clock.Time, p *quic.SentPacket, sp quic.Space) {
		if p.InFlight {
			s.AckedPackets++
			s.DataDelivered += p.Size
		}
	}
	h.OnPTO = func(now clock.Time, sp quic.Space, backoff int) {
		s.PTOfired++
	}
	return s
}

// rttObserver is implemented by *bbrv2.Controller; the simulator accepts it
// through this tiny interface so netsim need not import bbrv2.
type rttObserver interface {
	ObserveRTT(now clock.Time, rtt clock.Duration)
}

// WireRTTObserver forwards every raw RTT sample from the handler to an
// observer such as a BBRv2 controller.
func (s *Simulator) WireRTTObserver(o rttObserver) {
	s.handler.Config().OnRTTSample = o.ObserveRTT
}

// Send enqueues one data packet for transmission at the current clock time.
func (s *Simulator) Send(sp quic.Space, pn uint64, size int, ackEliciting bool) {
	now := s.clk.Now()
	p := &Packet{Space: sp, Number: pn, Size: size, SentAt: now}
	s.dataLink.schedule(p, DataFlow)
	sent := &quic.SentPacket{
		PacketNumber:      pn,
		Size:              size,
		SendTime:          now,
		AckEliciting:      ackEliciting,
		InFlight:          true,
		IsRetransmittable: ackEliciting,
	}
	_ = s.handler.Sent(sp, sent)
	s.DataSent += size
	if p.Dropped {
		return
	}
	s.schedule(p.ArriveAt, func(t clock.Time) { s.onDataArrival(p) })
}

func (s *Simulator) onDataArrival(p *Packet) {
	if s.recvSeen[p.Space] == nil {
		s.recvSeen[p.Space] = map[uint64]bool{}
	}
	if s.recvSeen[p.Space][p.Number] {
		return
	}
	s.recvSeen[p.Space][p.Number] = true
	if p.ECNCE {
		s.recvCE[p.Space]++
	} else {
		s.recvECT0[p.Space]++
	}
	if p.Number > s.largestReceived[p.Space] {
		s.largestReceived[p.Space] = p.Number
	}
	s.emitACK(p.Space)
}

// emitACK builds a multi-range ACK frame covering every received packet and
// sends it back over the ACK link.
func (s *Simulator) emitACK(sp quic.Space) {
	seen := s.recvSeen[sp]
	if len(seen) == 0 {
		return
	}
	pns := make([]uint64, 0, len(seen))
	for pn := range seen {
		pns = append(pns, pn)
	}
	sort.Slice(pns, func(i, j int) bool { return pns[i] > pns[j] })
	ranges := []quic.AckRange{}
	for _, pn := range pns {
		if n := len(ranges); n > 0 && ranges[n-1].Smallest == pn+1 {
			ranges[n-1].Smallest = pn
			continue
		}
		ranges = append(ranges, quic.AckRange{Smallest: pn, Largest: pn})
	}
	ackDelay := uint64(0) // receiver ACKs immediately; delay comes from the link
	frame := &quic.AckFrame{
		LargestAcked:     s.largestReceived[sp],
		AckDelayMicrosec: ackDelay,
		Ranges:           ranges,
		ECN: quic.ECNCounts{
			ECT0:    s.recvECT0[sp],
			ECNCE:   s.recvCE[sp],
			Present: s.recvCE[sp]+s.recvECT0[sp] > 0,
		},
	}
	now := s.clk.Now()
	ackPkt := &Packet{Space: sp, SentAt: now, Size: 1}
	s.ackLink.schedule(ackPkt, AckFlow)
	if ackPkt.Dropped {
		return
	}
	s.schedule(ackPkt.ArriveAt, func(t clock.Time) {
		_, _, _ = s.handler.ReceiveAck(sp, frame)
	})
}

func (s *Simulator) schedule(at clock.Time, fn func(now clock.Time)) {
	s.eventSeq++
	s.events = append(s.events, timedEvent{at: at, seq: s.eventSeq, run: fn})
}

// Run advances the event loop until no events remain before horizon, moving
// the injected clock to each event time and pumping the handler's timer
// whenever the loss-detection alarm expires.
func (s *Simulator) Run(horizon clock.Duration) {
	start := s.clk.Now()
	end := start.Add(horizon)
	for {
		s.pumpTimer()
		if len(s.events) == 0 {
			break
		}
		sort.SliceStable(s.events, func(i, j int) bool {
			if s.events[i].at != s.events[j].at {
				return s.events[i].at < s.events[j].at
			}
			return s.events[i].seq < s.events[j].seq
		})
		ev := s.events[0]
		s.events = s.events[1:]
		if ev.at.After(end) {
			break
		}
		s.clk.Set(ev.at)
		s.now = ev.at
		ev.run(ev.at)
	}
	s.clk.Set(end)
	s.pumpTimer()
}

// pumpTimer fires every due loss/PTO alarm, re-evaluating after each callback
// because the handler re-arms its timer inside OnTimeout.
func (s *Simulator) pumpTimer() {
	for i := 0; i < 1<<20; i++ {
		if !s.handler.AlarmDue() {
			return
		}
		_, _, _ = s.handler.OnTimeout()
	}
}
