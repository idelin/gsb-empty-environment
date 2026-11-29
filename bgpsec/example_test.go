package bgpsec_test

import (
	"bytes"
	"fmt"
	"net/netip"

	"formal.local/w30-06ea172fa2/bgpsec"
)

// Example demonstrates embedding the package in a border-router policy
// engine: parse an UPDATE, reject loops and AS_SET forgery, then run RPKI
// route origin validation on the announced prefix and origin AS.
func Example() {
	// Build a 4-octet AS UPDATE announcing 10.10.20.0/24, originated by 65002.
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(asPathAttr(4, bgpsec.ASSegment{
		Type: bgpsec.ASSequence, ASNs: []uint32{65001, 65002},
	}))
	attrs.Write(nextHopAttr("10.0.0.1"))
	msg := buildUpdate(nil, attrs.Bytes(),
		bgpsec.EncodePrefix(mustPrefix("10.10.20.0/24")))

	update, err := bgpsec.ParseUpdate(msg,
		bgpsec.WithLocalASN(64999),
		bgpsec.RejectASSet())
	if err != nil {
		fmt.Println("rejected:", err)
		return
	}

	engine := bgpsec.NewROAEngine()
	roa, err := bgpsec.NewROA(netip.MustParsePrefix("10.10.0.0/16"), 24, 65002)
	if err != nil {
		fmt.Println("roa:", err)
		return
	}
	_ = engine.AddROA(roa)

	for _, prefix := range update.NLRI {
		result := engine.Validate(prefix, update.OriginAS)
		fmt.Printf("%s origin AS%d -> %s\n", prefix, update.OriginAS, result)
	}

	// A hijack announcing a longer sub-prefix beyond maxLength is Invalid.
	hijack := engine.Validate(mustPrefix("10.10.20.0/25"), 65002)
	fmt.Println("sub-prefix hijack ->", hijack)

	// Output:
	// 10.10.20.0/24 origin AS65002 -> Valid
	// sub-prefix hijack -> Invalid
}
