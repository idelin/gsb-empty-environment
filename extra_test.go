package flowspec

import "testing"

func TestAllComponentTypesRoundTrip(t *testing.T) {
	rule := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
		PrefixComponent(TypeSrcPrefix, MustPrefix("192.0.2.0/24")),
		ScalarComponent(TypeIPProtocol, Eq(Scalar(1, 1)), Neq(Scalar(2, 1)).Anded()),
		ScalarComponent(TypePort, Eq(Scalar(53, 2))),
		ScalarComponent(TypeDstPort, Eq(Scalar(443, 2))),
		ScalarComponent(TypeSrcPort, Eq(Scalar(1024, 2))),
		ScalarComponent(TypeICMPType, Eq(Scalar(8, 1))),
		ScalarComponent(TypeICMPCode, Eq(Scalar(0, 1))),
		ScalarComponent(TypeTCPFlags, Match(Scalar(TCPFlagRst, 2), Scalar(TCPFlagRst, 2))),
		ScalarComponent(TypePacketLen, Lt(Scalar(100, 2)), Gt(Scalar(1500, 2))),
		ScalarComponent(TypeDSCP, Eq(Scalar(46, 1))),
		ScalarComponent(TypeFragment, Match(
			Scalar(FragmentDontFragment, 1),
			Scalar(FragmentDontFragment|FragmentIsFragment, 1),
		)),
	)
	wire, err := rule.MarshalNLRI()
	if err != nil {
		t.Fatal(err)
	}
	dec, err := UnmarshalNLRI(AFIIPv4, wire)
	if err != nil {
		t.Fatal(err)
	}
	if len(dec.Components) != 12 {
		t.Fatalf("decoded %d components, want 12", len(dec.Components))
	}
	if CompareRules(rule, dec) != 0 {
		t.Fatal("full type-1..12 rule did not round-trip identically")
	}

	// Spot-check the fragment MATCH operand.
	frag, ok := dec.Component(TypeFragment)
	if !ok || frag.Operands[0].Op != OpMatch {
		t.Fatalf("fragment MATCH lost: %+v", frag)
	}
}

func TestMalformedNLRIRejected(t *testing.T) {
	cases := map[string][]byte{
		"truncated length":  {TypeDstPort, 0x82},
		"length overruns":   {TypeDstPort, 0x82, 0x00, 0x50},
		"bad type":          {99, 0x01, 0x00},
		"empty prefix body": {TypeDstPrefix, 0x00},
	}
	for name, data := range cases {
		if _, err := UnmarshalNLRI(AFIIPv4, data); err == nil {
			t.Fatalf("case %q should fail to decode", name)
		}
	}
}

func TestIPv6Validation(t *testing.T) {
	rib := NewRIB()
	if err := rib.Add(UniRoute{Prefix: MustPrefix("2001:db8::/32"), OriginAS: 65010}); err != nil {
		t.Fatal(err)
	}
	if err := rib.Add(UniRoute{Prefix: MustPrefix("2001:db8:1::/48"), OriginAS: 65099}); err != nil {
		t.Fatal(err)
	}
	v := NewValidator(rib)

	rule := NewRule(AFIIPv6, 65010,
		PrefixComponent(TypeDstPrefix, MustPrefix("2001:db8::/32")),
	)
	res := v.Validate(rule)
	if res.Valid || res.Reason != ReasonMoreSpecificAS {
		t.Fatalf("IPv6 more-specific check failed: %+v", res)
	}

	narrow := NewRule(AFIIPv6, 65099,
		PrefixComponent(TypeDstPrefix, MustPrefix("2001:db8:1::/48")),
	)
	if res := v.Validate(narrow); !res.Valid {
		t.Fatalf("IPv6 exact-origin rule should validate: %+v", res)
	}
}

func TestICMPAndFragmentMatching(t *testing.T) {
	rule := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("0.0.0.0/0")),
		ScalarComponent(TypeICMPType, Eq(Scalar(8, 1))),
		ScalarComponent(TypeICMPCode, Eq(Scalar(0, 1))),
		ScalarComponent(TypeFragment,
			Match(Scalar(FragmentDontFragment, 1), Scalar(FragmentDontFragment, 1))),
	)
	echo := Packet{
		DstAddr:  mustAddr("198.51.100.7"),
		IsICMP:   true,
		ICMPType: 8,
		ICMPCode: 0,
		Fragment: FragmentDontFragment,
	}
	if !rule.Match(echo) {
		t.Fatal("ICMP echo with DF set should match")
	}
	echo.Fragment = FragmentIsFragment
	if rule.Match(echo) {
		t.Fatal("fragmented packet must fail DF match")
	}
}

func TestExtendedCommunityMarshalRoundTrip(t *testing.T) {
	ec := TrafficMarkingEC(46)
	wire := ec.MarshalEC()
	back := UnmarshalEC(wire)
	if back != ec {
		t.Fatalf("EC round trip mismatch: %+v vs %+v", ec, back)
	}
	action, _ := ParseActions([]ExtendedCommunity{
		TrafficRateEC(0),
		TrafficActionEC(ActionTerminal | ActionSample),
	})
	if !action.Discard() || !action.Terminal || !action.Sample {
		t.Fatalf("combined action parsed wrong: %+v", action)
	}
}

func TestUnknownCommunityIgnored(t *testing.T) {
	ec := ExtendedCommunity{Type: 0x8099}
	action, err := ParseActions([]ExtendedCommunity{ec})
	if err != nil {
		t.Fatal(err)
	}
	if action.RateLimit || action.Redirect || action.MarkDSCP {
		t.Fatalf("unknown community must be ignored, got %+v", action)
	}
}
