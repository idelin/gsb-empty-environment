package ipreasm_test

import (
	"fmt"
	"net/netip"

	"prescreen.local/ps-966e1d48c9/ipreasm"
)

func ExampleEngine() {
	engine := ipreasm.NewEngine(ipreasm.Config{
		OverlapPolicy:        ipreasm.PolicyFirstWins,
		MaxMemory:            1 << 20,
		MaxFragmentsPerQueue: 16,
		MinFragmentSize:      8,
	})
	key := ipreasm.Key{
		Family:   ipreasm.IPv4,
		Src:      netip.MustParseAddr("192.0.2.1"),
		Dst:      netip.MustParseAddr("192.0.2.2"),
		Protocol: 17,
		ID:       0x1234,
	}
	feed := func(off int, more bool, payload []byte) *ipreasm.Datagram {
		dg, err := engine.Process(ipreasm.Fragment{
			Key:           key,
			Offset:        off,
			MoreFragments: more,
			Payload:       payload,
			HeaderLen:     20,
		})
		if err != nil {
			panic(err)
		}
		return dg
	}

	// Arrival order is deliberately out of order: middle, final, first.
	if dg := feed(16, true, []byte("CCCCCCCC")); dg != nil {
		panic("middle fragment cannot complete the datagram")
	}
	if dg := feed(24, false, []byte("DDDDDDDD")); dg != nil {
		panic("final fragment with outstanding holes cannot complete")
	}
	dg := feed(0, true, []byte("AAAAAAAABBBBBBBB"))
	fmt.Printf("reassembled %d bytes, protocol=%d, active queues=%d\n",
		len(dg.Payload), dg.Protocol, engine.Stats().ActiveQueues)
	fmt.Printf("payload=%s\n", dg.Payload)
	// Output:
	// reassembled 32 bytes, protocol=17, active queues=0
	// payload=AAAAAAAABBBBBBBBCCCCCCCCDDDDDDDD
}
