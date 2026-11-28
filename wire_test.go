package flowspec

import (
	"bytes"
	"testing"
)

func TestVLLengthRoundTrip(t *testing.T) {
	cases := []uint16{0, 1, 0x7f, 0x80, 0xff, 0x100, 0x3fff}
	for _, want := range cases {
		b := appendVLNum(nil, want)
		got, n, err := readVLNum(b)
		if err != nil {
			t.Fatalf("readVLNum error for %d: %v", want, err)
		}
		if got != want || n != len(b) {
			t.Fatalf("VL round trip want %d (len %d), got %d (len %d)", want, len(b), got, n)
		}
	}
}

func TestNLRIRoundTripMixedComponents(t *testing.T) {
	rule := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.10.0.0/16")),
		PrefixComponent(TypeSrcPrefix, MustPrefix("192.0.2.0/24")),
		ScalarComponent(TypeIPProtocol, Eq(Scalar(6, 1))),
		ScalarComponent(TypeDstPort,
			Eq(Scalar(80, 2)),
			Eq(Scalar(443, 2)),
		),
		ScalarComponent(TypePacketLen,
			Gt(Scalar(1500, 2)).Anded(),
			Lt(Scalar(9000, 2)),
		),
		ScalarComponent(TypeDSCP, Neq(Scalar(0, 1))),
	)

	wire, err := rule.MarshalNLRI()
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	decoded, err := UnmarshalNLRI(AFIIPv4, wire)
	if err != nil {
		t.Fatalf("unmarshal: %v", err)
	}
	if CompareRules(rule, decoded) != 0 {
		t.Fatalf("round trip changed total order:\n%s\nvs\n%s", dump(rule), dump(decoded))
	}
	rewire, err := decoded.MarshalNLRI()
	if err != nil || !bytes.Equal(wire, rewire) {
		t.Fatalf("re-marshal mismatch: %v", err)
	}
}

func TestPrefixEncoding(t *testing.T) {
	rule := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.20.30.40/22")),
	)
	wire, err := rule.MarshalNLRI()
	if err != nil {
		t.Fatal(err)
	}
	// type(1) + VL length of (prefix-len octet + ceil(22/8)=3 bytes) = 4
	want := []byte{TypeDstPrefix, 4, 22, 10, 20, 28}
	if !bytes.Equal(wire, want) {
		t.Fatalf("prefix wire want %v got %v", want, wire)
	}
}

func TestIPv6PrefixRoundTrip(t *testing.T) {
	rule := NewRule(AFIIPv6, 65010,
		PrefixComponent(TypeDstPrefix, MustPrefix("2001:db8::/32")),
		ScalarComponent(TypeIPProtocol, Eq(Scalar(17, 1))),
	)
	wire, err := rule.MarshalNLRI()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := UnmarshalNLRI(AFIIPv6, wire)
	if err != nil {
		t.Fatal(err)
	}
	if CompareRules(rule, decoded) != 0 {
		t.Fatal("IPv6 round trip changed ordering")
	}
}

func TestMatchOperandRoundTrip(t *testing.T) {
	rule := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("0.0.0.0/0")),
		ScalarComponent(TypeTCPFlags,
			Match(Scalar(TCPFlagSyn, 2), Scalar(TCPFlagSyn|TCPFlagAck, 2)),
		),
	)
	wire, err := rule.MarshalNLRI()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := UnmarshalNLRI(AFIIPv4, wire)
	if err != nil {
		t.Fatal(err)
	}
	c, ok := decoded.Component(TypeTCPFlags)
	if !ok || c.Operands[0].Op != OpMatch {
		t.Fatalf("expected MATCH operand, got %+v", c)
	}
}

func TestAFIMismatchRejected(t *testing.T) {
	rule := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("2001:db8::/32")),
	)
	if _, err := rule.MarshalNLRI(); err == nil {
		t.Fatal("expected AFI/prefix mismatch error")
	}
}
