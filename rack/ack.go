package rack

import "time"

// OnACK processes one cumulative ACK together with optional SACK blocks.
//
// Duplicate-SACK blocks are detected in the usual way: a block whose left
// edge is below the cumulative ACK, or a first block contained in a later
// block, is treated as a DSACK.  DSACK blocks are not used as delivery
// evidence; instead they grow the reordering window and may mark a
// retransmission (including a TLP probe) spurious.
func (d *Detector) OnACK(ack uint32, sacks []SACKBlock, now time.Time) Result {
	var res Result
	if !d.started {
		return res
	}

	d.eventReordered = false
	res.TLP = d.observeTLPAck(ack, sacks)

	dsacks, normal := splitDSACK(ack, sacks)
	for _, block := range dsacks {
		tlp := d.applyDSACK(block)
		res.DSACK = append(res.DSACK, block)
		res.Spurious = true
		if tlp != TLPNone {
			res.TLP = tlp
		}
	}
	if len(dsacks) > 0 {
		d.eventReordered = true
	}

	d.processCumAck(ack, now, &res)
	for _, block := range normal {
		d.applySACK(block, now, &res)
	}

	if d.eventReordered {
		d.noteReordering()
		res.Reordered = true
	}

	res.Lost = d.detectLoss()
	d.maybeEndRecovery()
	if len(d.segments) > 0 {
		d.ptoAnchor = now
	}
	return res
}

// OnACKOnly is a convenience wrapper for a cumulative ACK without SACK
// information.
func (d *Detector) OnACKOnly(ack uint32, now time.Time) Result {
	return d.OnACK(ack, nil, now)
}

// OnSACK processes SACK-only feedback.  The current cumulative ACK is used to
// locate DSACK blocks.
func (d *Detector) OnSACK(blocks []SACKBlock, now time.Time) Result {
	return d.OnACK(d.sndUna, blocks, now)
}

// OnDSACK feeds an explicitly identified duplicate-SACK block to the
// detector.  It is useful when the transport stack already performs RFC 2883
// classification.
func (d *Detector) OnDSACK(block SACKBlock, now time.Time) Result {
	var res Result
	if !block.Valid() {
		return res
	}
	d.eventReordered = false
	tlp := d.applyDSACK(block)
	res.DSACK = []SACKBlock{block}
	res.Spurious = true
	res.Reordered = true
	res.TLP = tlp
	d.noteReordering()
	res.Lost = d.detectLoss()
	d.maybeEndRecovery()
	if len(d.segments) > 0 {
		d.ptoAnchor = now
	}
	return res
}

// splitDSACK separates duplicate-SACK blocks from ordinary SACK blocks.
func splitDSACK(cumAck uint32, blocks []SACKBlock) (dsack, normal []SACKBlock) {
	for i, block := range blocks {
		if !block.Valid() {
			continue
		}
		if SeqLess(block.Start, cumAck) {
			dsack = append(dsack, block)
			continue
		}
		if i == 0 && len(blocks) > 1 {
			next := blocks[1]
			if next.Valid() && rangeContains(next.Start, next.End, block.Start, block.End) {
				dsack = append(dsack, block)
				continue
			}
		}
		normal = append(normal, block)
	}
	return dsack, normal
}

// processCumAck delivers and removes the prefix up to ack.
func (d *Detector) processCumAck(ack uint32, now time.Time, res *Result) {
	for _, s := range d.segments {
		if s.Acked {
			continue
		}
		if SeqLessEq(s.EndSeq, ack) {
			if !s.Sacked {
				spuriousLoss := d.lossWasSpurious(s)
				d.deliver(s, s.EndSeq, now)
				if spuriousLoss {
					d.eventReordered = true
				}
				res.Delivered = append(res.Delivered, s)
			}
			s.Acked = true
			s.Lost = false
			res.Acked = append(res.Acked, s)
			continue
		}
		// A cumulative ACK can end in the middle of a segment when the
		// receiver coalesces or trims segments.  Deliver the prefix and keep
		// the remainder on the scoreboard.
		if !s.Sacked && SeqLess(s.Seq, ack) && SeqLess(ack, s.EndSeq) {
			frag := *s
			frag.EndSeq = ack
			frag.Lost = false
			spuriousLoss := d.lossWasSpurious(s)
			d.deliver(&frag, ack, now)
			if spuriousLoss {
				d.eventReordered = true
			}
			res.Delivered = append(res.Delivered, &frag)
			s.Seq = ack
		}
	}
	if SeqGreater(ack, d.sndUna) {
		d.sndUna = ack
	}
	d.removeAcked()
}

// applySACK marks the portion of the scoreboard covered by block as SACKed.
// Blocks that partially cover a segment split it; the delivered fragment is
// reported in res.Delivered while the unsacked remainders stay in the queue.
func (d *Detector) applySACK(block SACKBlock, now time.Time, res *Result) {
	if !block.Valid() {
		return
	}
	out := make([]*Segment, 0, len(d.segments)+1)
	for _, s := range d.segments {
		if s.Acked || s.Sacked || !rangesOverlap(s.Seq, s.EndSeq, block.Start, block.End) {
			out = append(out, s)
			continue
		}

		ovStart := s.Seq
		if SeqGreater(block.Start, ovStart) {
			ovStart = block.Start
		}
		ovEnd := s.EndSeq
		if SeqLess(block.End, ovEnd) {
			ovEnd = block.End
		}
		if !SeqLess(ovStart, ovEnd) {
			out = append(out, s)
			continue
		}

		spuriousLoss := d.lossWasSpurious(s)
		if ovStart == s.Seq && ovEnd == s.EndSeq {
			d.deliver(s, s.EndSeq, now)
			res.Delivered = append(res.Delivered, s)
			if spuriousLoss {
				d.eventReordered = true
			}
			s.Sacked = true
			s.Lost = false
			out = append(out, s)
			continue
		}

		frag := *s
		frag.Seq = ovStart
		frag.EndSeq = ovEnd
		frag.Sacked = true
		frag.Lost = false
		d.deliver(&frag, frag.EndSeq, now)
		res.Delivered = append(res.Delivered, &frag)
		if spuriousLoss {
			d.eventReordered = true
		}

		left := SeqLess(s.Seq, ovStart)
		right := SeqLess(ovEnd, s.EndSeq)
		switch {
		case left && right:
			rightPart := *s
			rightPart.Seq = ovEnd
			rightPart.Lost = false
			s.EndSeq = ovStart
			s.Lost = false
			out = append(out, s, &rightPart)
		case left:
			s.EndSeq = ovStart
			s.Lost = false
			out = append(out, s)
		case right:
			s.Seq = ovEnd
			s.Lost = false
			out = append(out, s)
		}
	}
	d.segments = out
}

// deliver incorporates one delivered segment (or fragment) into RACK state.
//
// The retransmission-ambiguity guard is applied exactly as specified by RFC
// 8985: if the segment was retransmitted and the feedback arrives less than
// min_rtt after that retransmission, the feedback is assumed to refer to the
// original transmission and RACK.xmit_ts / RACK.end_seq are not advanced.
func (d *Detector) deliver(s *Segment, endSeq uint32, now time.Time) {
	sample := now.Sub(s.XmitTS)
	ambiguous := s.Retransmitted && d.haveRTT && d.minRTT > 0 && sample < d.minRTT
	if ambiguous {
		return
	}

	// Karn's rule: do not feed retransmitted segments into SRTT.
	if !s.Retransmitted {
		d.updateSRTT(sample)
	}

	if d.haveRACK && tupleLess(s.XmitTS, endSeq, d.rackXmitTS, d.rackEndSeq) {
		d.eventReordered = true
	}
	if !d.haveRACK || tupleGreater(s.XmitTS, endSeq, d.rackXmitTS, d.rackEndSeq) {
		d.rackXmitTS = s.XmitTS
		d.rackEndSeq = endSeq
		d.rackRTT = sample
		d.haveRACK = true
	}
}

func (d *Detector) applyDSACK(block SACKBlock) TLPOutcome {
	for _, s := range d.segments {
		if rangesOverlap(s.Seq, s.EndSeq, block.Start, block.End) {
			if s.Retransmitted {
				s.Spurious = true
			}
			s.Lost = false
			s.Sacked = true
		}
	}
	for _, s := range d.history {
		if rangesOverlap(s.Seq, s.EndSeq, block.Start, block.End) && s.Retransmitted {
			s.Spurious = true
		}
	}

	// A DSACK covering the TLP probe proves that the original tail data
	// arrived and the probe was unnecessary.
	if d.tlpProbe != nil &&
		rangesOverlap(d.tlpProbe.Seq, d.tlpProbe.EndSeq, block.Start, block.End) {
		d.tlpActive = false
		d.tlpOutcome = TLPSpurious
		d.tlpProbeCount = 0
		return TLPSpurious
	}
	return TLPNone
}

func (d *Detector) removeAcked() {
	if len(d.segments) == 0 {
		return
	}
	kept := d.segments[:0]
	for _, s := range d.segments {
		if s.Acked {
			d.addHistory(s)
		} else {
			kept = append(kept, s)
		}
	}
	d.segments = kept
}

func (d *Detector) addHistory(s *Segment) {
	d.history = append(d.history, s)
	if len(d.history) > historyLimit {
		copy(d.history, d.history[len(d.history)-historyLimit:])
		d.history = d.history[:historyLimit]
	}
}

// detectLoss applies the RACK ordering rule to the current scoreboard.
func (d *Detector) detectLoss() []*Segment {
	if !d.haveRACK {
		return nil
	}
	var lost []*Segment
	for _, s := range d.segments {
		if s.Acked || s.Sacked || s.Lost {
			continue
		}
		// A TLP probe gets a chance to be acknowledged before it can be
		// declared lost.  Without this guard the probe's own ACK/duplicate
		// ACK could trigger a false fast-retransmit.
		if d.tlpActive && s == d.tlpProbe {
			continue
		}
		if !tupleLess(s.XmitTS, s.EndSeq, d.rackXmitTS, d.rackEndSeq) {
			continue
		}
		if d.rackXmitTS.Sub(s.XmitTS) > d.reoWnd {
			s.Lost = true
			s.lostXmit = s.XmitCount
			lost = append(lost, s)
		}
	}
	if len(lost) == 0 {
		return nil
	}
	if !d.inRecovery {
		d.inRecovery = true
		d.recoveryEnd = d.sndNxt
		d.recoveryReordered = d.eventReordered
		d.retransCount = 0
	}
	d.refreshReoWnd()
	return lost
}

// lossWasSpurious reports whether a delivered segment proves an earlier loss
// declaration wrong.  If the segment has been retransmitted since it was
// marked lost, the ACK may simply be for that retransmission, so it is not
// counted as reordering evidence without a DSACK.
func (d *Detector) lossWasSpurious(s *Segment) bool {
	return s.Lost && s.XmitCount == s.lostXmit
}

// maybeEndRecovery leaves recovery once all data that was outstanding when
// recovery began has been delivered.
func (d *Detector) maybeEndRecovery() {
	if !d.inRecovery {
		return
	}
	for _, s := range d.segments {
		if s.Acked || s.Sacked {
			continue
		}
		if SeqLess(s.Seq, d.recoveryEnd) {
			return
		}
	}

	d.inRecovery = false
	d.retransCount = 0
	if d.recoveryReordered {
		d.goodRecoveries = 0
	} else {
		d.goodRecoveries++
		if d.goodRecoveries >= d.cfg.ReoWndDecrAfter {
			d.goodRecoveries = 0
			if d.reoWndIncr > 0 {
				d.reoWndIncr--
			}
		}
	}
	d.recoveryReordered = false
	d.refreshReoWnd()
}

// observeTLPAck compares an ACK with tlp_high_seq and updates probe state.
func (d *Detector) observeTLPAck(ack uint32, sacks []SACKBlock) TLPOutcome {
	if !d.tlpActive {
		return TLPNone
	}

	coversHigh := SeqGreaterEq(ack, d.tlpHighSeq)
	if !coversHigh {
		for _, block := range sacks {
			if block.Valid() && SeqGreaterEq(block.End, d.tlpHighSeq) {
				coversHigh = true
				break
			}
		}
	}
	if coversHigh {
		d.tlpActive = false
		d.tlpOutcome = TLPRepaired
		d.tlpProbeCount = 0
		return TLPRepaired
	}

	if !SeqGreater(ack, d.sndUna) && !sackAdvances(sacks, d.sndUna) {
		// A duplicate ACK that does not cover tlp_high_seq is not evidence
		// that the probe was lost.  Keep protecting it.
		d.tlpDupAcks++
		d.tlpOutcome = TLPDuplicate
		return TLPDuplicate
	}
	return TLPNone
}

func sackAdvances(blocks []SACKBlock, sndUna uint32) bool {
	for _, block := range blocks {
		if block.Valid() && SeqGreater(block.End, sndUna) {
			return true
		}
	}
	return false
}
