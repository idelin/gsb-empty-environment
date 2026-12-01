package quic

import "prescreen.local/ps-b942e73690/clock"

// Sent records transmission of one packet in the given packet number space.
// Packet numbers must be strictly increasing within a space, matching the
// QUIC wire requirement.
func (h *Handler) Sent(space Space, p *SentPacket) error {
	if space < SpaceInitial || space > SpaceAppData {
		return ErrUnknownSpace
	}
	s := &h.spaces[space]
	if len(s.history) > 0 {
		last := s.history[len(s.history)-1].PacketNumber
		if p.PacketNumber <= last {
			return ErrPacketNumberRegression
		}
	}
	if p.SendTime == 0 {
		p.SendTime = h.clock.Now()
	}
	s.history = append(s.history, p)
	if p.InFlight {
		h.bytesInFlight += p.Size
		if h.cc != nil {
			h.cc.OnSent(p.SendTime, p.Size)
		}
	}
	if p.AckEliciting {
		s.ackElicitingInFlight++
		s.lastAckElicitingTime = p.SendTime
		s.lastAckElicitingPkt = p
	}
	h.setLossDetectionTimer()
	return nil
}

// ReceiveAck processes an ACK frame for one space. It performs, in order:
//
//  1. RTT measurement from the largest newly acknowledged packet, with the
//     ack_delay handling of RFC 9002 Section 5.3.1.
//  2. Multi-range acknowledgement: every in-flight packet covered by any ACK
//     range is removed and reported to the congestion controller.
//  3. Delivery-rate ("rate sample") computation for the BBR controller.
//  4. ECN-CE delta processing, kept distinct from loss handling.
//  5. Loss detection (packet threshold + time threshold) and timer re-arm.
//
// It returns the number of newly acknowledged and newly declared-lost
// in-flight packets.
func (h *Handler) ReceiveAck(space Space, f *AckFrame) (acked, lost int, err error) {
	if space < SpaceInitial || space > SpaceAppData {
		return 0, 0, ErrUnknownSpace
	}
	now := h.clock.Now()
	s := &h.spaces[space]

	// RFC 9002 Section 6.2: ignore frames that do not advance largest acked.
	if s.haveAcked && f.LargestAcked <= s.largestAcked {
		h.setLossDetectionTimer()
		return 0, 0, nil
	}

	// ---- RTT sample from the largest newly acked packet (RFC A.7) ----
	var largestSent *SentPacket
	if idx := s.indexOf(f.LargestAcked); idx < len(s.history) &&
		s.history[idx].PacketNumber == f.LargestAcked {
		largestSent = s.history[idx]
	}
	if largestSent != nil {
		latestRTT := now.Sub(largestSent.SendTime)
		ackDelay := clock.Duration(f.AckDelayMicrosec) * 1_000
		if rerr := h.rtt.UpdateRTT(now, latestRTT, ackDelay); rerr != nil {
			return 0, 0, rerr
		}
		if latestRTT > 0 && h.cfg.OnRTTSample != nil {
			h.cfg.OnRTTSample(now, latestRTT)
		}
	}

	// ---- Multi-range acknowledgement ---------------------------------
	var ackedPackets []*SentPacket
	for _, r := range f.Ranges {
		start := s.indexOf(r.Smallest)
		for i := start; i < len(s.history); i++ {
			p := s.history[i]
			if p.PacketNumber > r.Largest {
				break
			}
			if p.PacketNumber >= r.Smallest {
				ackedPackets = append(ackedPackets, p)
			}
		}
	}

	// Delivery-rate sample: computed from the "oldest" acked packet, i.e. the
	// one whose delivery_time snapshot is earliest, mirroring the TCP/BBR
	// rate-sample convention.
	var rateSample int64
	var oldest *SentPacket
	for _, p := range ackedPackets {
		if oldest == nil || p.DeliveredTime < oldest.DeliveredTime {
			oldest = p
		}
	}
	if oldest != nil && oldest.InFlight {
		interval := now.Sub(oldest.DeliveredTime)
		h.totalDelivered += ackBytes(ackedPackets)
		if h.totalDeliveredTime == 0 {
			h.totalDeliveredTime = oldest.SendTime
		}
		if interval > 0 {
			delivered := h.totalDelivered - oldest.Delivered
			if delivered > 0 {
				rateSample = int64(delivered) * 1_000_000_000 / int64(interval)
			}
		}
		h.totalDeliveredTime = now
	}
	ackElicitingAcked := 0
	for _, p := range ackedPackets {
		if p.InFlight {
			h.bytesInFlight -= p.Size
			acked++
			ackElicitingAcked++
			if h.cc != nil {
				h.cc.OnAcked(now, p.Size, rateSample)
			}
		}
		if p.AckEliciting && s.ackElicitingInFlight > 0 {
			s.ackElicitingInFlight--
		}
		if h.OnAcked != nil {
			h.OnAcked(now, p, space)
		}
	}
	s.removePackets(ackedPackets)

	// PTO backoff resets whenever an ack-eliciting packet is acknowledged.
	if ackElicitingAcked > 0 {
		s.ptoCount = 0
		for i := range h.spaces {
			h.spaces[i].ptoCount = 0
		}
	}
	if !s.haveAcked || f.LargestAcked > s.largestAcked {
		s.largestAcked = f.LargestAcked
		s.haveAcked = true
	}

	// ---- ECN-CE delta (RFC 9002 Section 7.2 / Appendix A.10) ---------
	if f.ECN.Present {
		if err := h.processECN(space, f.ECN, len(ackedPackets)); err != nil {
			return acked, 0, err
		}
	}

	// ---- Loss detection ----------------------------------------------
	lost = h.detectLoss(space, now)

	h.setLossDetectionTimer()
	return acked, lost, nil
}

func ackBytes(ps []*SentPacket) int {
	n := 0
	for _, p := range ps {
		if p.InFlight {
			n += p.Size
		}
	}
	return n
}

// removePackets drops acknowledged packets from the history while preserving
// ascending order.
func (s *packetSpace) removePackets(acked []*SentPacket) {
	if len(acked) == 0 {
		return
	}
	drop := make(map[uint64]struct{}, len(acked))
	for _, p := range acked {
		drop[p.PacketNumber] = struct{}{}
	}
	kept := s.history[:0]
	for _, p := range s.history {
		if _, ok := drop[p.PacketNumber]; !ok {
			kept = append(kept, p)
		}
	}
	s.history = kept
	// Recompute PTO arming inputs if the last ack-eliciting packet vanished.
	found := false
	for i := len(s.history) - 1; i >= 0; i-- {
		if s.history[i].AckEliciting {
			s.lastAckElicitingPkt = s.history[i]
			s.lastAckElicitingTime = s.history[i].SendTime
			found = true
			break
		}
	}
	if !found {
		s.lastAckElicitingPkt = nil
		s.lastAckElicitingTime = 0
	}
}

// processECN validates monotonic ECN counters and forwards only the CE
// increment, together with the number of newly acked packets, to the
// controller. ECN marks and packet losses are deliberately separate signals.
func (h *Handler) processECN(space Space, cur ECNCounts, ackedPackets int) error {
	prev := h.ecn[space]
	if prev.Present {
		if cur.ECT0 < prev.ECT0 || cur.ECT1 < prev.ECT1 || cur.ECNCE < prev.ECNCE {
			return ErrECNRegression
		}
	}
	h.ecn[space] = cur
	ce := int(0)
	if prev.Present {
		ce = int(cur.ECNCE - prev.ECNCE)
	} else {
		ce = int(cur.ECNCE)
	}
	if ce > 0 && h.cc != nil && ackedPackets > 0 {
		h.cc.OnECN(h.clock.Now(), ce, ackedPackets)
	}
	return nil
}

// detectLoss implements RFC 9002 Section 6.1.1:
//
//   - Packet threshold: a packet is lost when a packet at least
//     kPacketThreshold (3) packet numbers larger has been acknowledged.
//   - Time threshold: a packet is lost once it has been outstanding longer
//     than (9/8) * max(smoothed_rtt, latest_rtt).
//
// Packets larger than the largest acknowledged can never be declared lost.
func (h *Handler) detectLoss(space Space, now clock.Time) int {
	s := &h.spaces[space]
	if !s.haveAcked || len(s.history) == 0 {
		return 0
	}
	lossDelay := h.lossTimeThreshold()
	// A packet is lost once a packet (kPacketThreshold-1) numbers larger has
	// been acknowledged, i.e. pn <= largestAcked - (kPacketThreshold - 1).
	cutoff := uint64(0)
	if s.largestAcked+1 >= uint64(h.cfg.PacketThreshold) {
		cutoff = s.largestAcked + 1 - uint64(h.cfg.PacketThreshold)
	}
	lost := 0
	kept := s.history[:0]
	for _, p := range s.history {
		isLost := false
		if p.PacketNumber < s.largestAcked {
			if p.PacketNumber <= cutoff {
				isLost = true
			} else if now.Sub(p.SendTime) > lossDelay {
				isLost = true
			}
		}
		if isLost {
			lost++
			if p.InFlight {
				h.bytesInFlight -= p.Size
				if h.cc != nil {
					h.cc.OnLost(now, p.Size)
				}
			}
			if p.AckEliciting && s.ackElicitingInFlight > 0 {
				s.ackElicitingInFlight--
			}
			if h.OnLost != nil {
				h.OnLost(now, p, space)
			}
			continue
		}
		kept = append(kept, p)
	}
	s.history = kept
	return lost
}

// lossTimeThreshold returns (9/8) * max(smoothed_rtt, latest_rtt), using
// integer arithmetic so simulations are bit-deterministic.
func (h *Handler) lossTimeThreshold() clock.Duration {
	base := h.rtt.SmoothedRTT()
	if h.rtt.LatestRTT() > base {
		base = h.rtt.LatestRTT()
	}
	return base * clock.Duration(h.cfg.TimeThresholdNum) /
		clock.Duration(h.cfg.TimeThresholdDen)
}
