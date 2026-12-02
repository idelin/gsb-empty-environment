package ikechild_test

import (
	"fmt"

	"prescreen.local/ps-ffecf0f8fb/ikechild"
)

func ExampleArbitrate() {
	// Two gateways cross-initiate REKEY_SA with these initiator nonces.
	// The endpoint owning the lexicographically smaller nonce wins.
	winner, err := ikechild.Arbitrate([]byte{0x01, 0x00}, []byte{0x02, 0x00})
	fmt.Printf("winner=%s err=%v\n", winner, err == nil)
	// Output: winner=local err=true
}

func ExampleNarrowSelectors() {
	proposed := []ikechild.TrafficSelector{
		ikechild.MustIPv4TS(6, "10.0.1.0", "10.0.1.255", 1024, 65535),
	}
	policy := []ikechild.TrafficSelector{
		ikechild.MustIPv4TS(0, "10.0.0.0", "10.0.255.255", 0, 65535),
	}
	narrowed := ikechild.NarrowSelectors(proposed, policy)
	ts := narrowed[0]
	fmt.Printf("proto=%d ports=%d-%d net=%s\n", ts.Protocol, ts.StartPort, ts.EndPort, ts.StartIP.String()+"/24")
	// Output: proto=6 ports=1024-65535 net=10.0.1.0/24
}
