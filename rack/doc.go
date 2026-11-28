// Package rack implements loss detection for TCP using the RACK-TLP
// algorithm described in RFC 8985.
//
// RACK replaces the traditional three-duplicate-ACK heuristic with a
// transmission-time ordering rule: if a packet was sent before a packet that
// has since been delivered, and the difference between their transmission
// times is larger than the reordering window, the older packet is declared
// lost.  Because the rule is based on time rather than ACK counts, it can
// recover from a lost retransmission without waiting for an RTO.
//
// The package also implements:
//
//   - the retransmission-ambiguity guard required by RFC 8985: an ACK for a
//     retransmitted segment is not allowed to advance the RACK state when it
//     arrives less than min_rtt after the retransmission;
//   - an adaptive reordering window driven by DSACK and out-of-order
//     deliveries, capped at one SRTT and reduced after consecutive clean
//     recoveries;
//   - Tail Loss Probe (TLP) scheduling with the 200 ms WCDelAckT extension
//     for a single outstanding packet, tlp_high_seq tracking, and explicit
//     distinctions between a probe that repairs the tail and a probe that is
//     shown to be spurious (for example by a DSACK or a duplicate ACK);
//   - all sequence-number comparisons in 32-bit serial-number arithmetic, so
//     the scoreboard works across the sequence-number wraparound boundary.
//
// A Detector owns a send queue.  Callers add newly transmitted segments with
// Send, notify retransmissions with Retransmit, and feed receiver feedback to
// OnACK (cumulative ACK plus optional SACK blocks) or OnDSACK.  The Result
// returned by an input method lists newly delivered and newly lost segments.
// PTODeadline and OnTLPTimer drive tail-loss probing.
//
// A typical loop is:
//
//	d := rack.New(rack.DefaultConfig())
//	seg := d.Send(seq, end, now)
//	...
//	res := d.OnACK(ack, sacks, now)
//	for _, lost := range res.Lost {
//		d.Retransmit(lost, now)
//	}
//	if probe, ok := d.OnTLPTimer(now); ok {
//		_ = probe // transmit probe.Segment
//	}
//
// The package has no dependencies outside the Go standard library.
package rack
