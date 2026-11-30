package quic

import (
	"fmt"
	"time"
)

// ExampleRecovery shows the minimal driver loop: record sent packets, process
// ACK frames and react to declared losses.
func ExampleRecovery() {
	r, err := New(Config{InitialRTT: 100 * time.Millisecond})
	if err != nil {
		panic(err)
	}

	now := time.Unix(0, 0)
	for pn := PacketNumber(0); pn < 6; pn++ {
		if err := r.OnPacketSent(now, SentPacket{
			Space:        SpaceApplication,
			PacketNumber: pn,
			Size:         1200,
			AckEliciting: true,
		}); err != nil {
			panic(err)
		}
	}

	now = now.Add(100 * time.Millisecond)
	out, err := r.OnAckReceived(now, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{Smallest: 5, Largest: 5}},
	})
	if err != nil {
		panic(err)
	}
	for _, lost := range out.Lost {
		fmt.Println(lost.PacketNumber)
	}

	// Output:
	// 0
	// 1
	// 2
}
