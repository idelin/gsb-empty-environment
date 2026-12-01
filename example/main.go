// Example: a minimal, fully deterministic QUIC sender loop driven by an
// injected clock. It wires the BBRv2 controller into the RFC 9002 loss
// detector, sends ApplicationData packets and pumps the loss/PTO timer.
package main

import (
	"fmt"

	"prescreen.local/ps-b942e73690/bbrv2"
	"prescreen.local/ps-b942e73690/clock"
	"prescreen.local/ps-b942e73690/quic"
)

func main() {
	clk := clock.NewManualClock()
	cc := bbrv2.New(clk, bbrv2.Config{MaxDatagramSize: 1200})
	h := quic.NewHandler(clk, cc, quic.Config{})
	h.Config().OnRTTSample = cc.ObserveRTT
	h.HandshakeConfirmed()

	// Transmit ten ack-eliciting ApplicationData packets.
	for pn := uint64(0); pn < 10; pn++ {
		if !h.CanSend() {
			break // congestion window exhausted
		}
		if err := h.Sent(quic.SpaceAppData, &quic.SentPacket{
			PacketNumber:      pn,
			Size:              1200,
			SendTime:          clk.Now(),
			AckEliciting:      true,
			InFlight:          true,
			IsRetransmittable: true,
		}); err != nil {
			panic(err)
		}
		clk.Advance(clock.Milliseconds(1))
	}

	// A multi-range ACK arrives acknowledging packets 0..4 and 7..9.
	frame := &quic.AckFrame{
		LargestAcked:     9,
		AckDelayMicrosec: 0,
		Ranges: []quic.AckRange{
			{Smallest: 7, Largest: 9},
			{Smallest: 0, Largest: 4},
		},
	}
	acked, lost, err := h.ReceiveAck(quic.SpaceAppData, frame)
	if err != nil {
		panic(err)
	}

	kind, deadline, armed := h.Alarm()
	fmt.Printf("acked=%d lost=%d state=%s cwnd=%d inflight=%d alarm=%v@%d armed=%v\n",
		acked, lost, cc.State(), cc.Cwnd(), cc.Inflight(), kind, deadline, armed)
}
