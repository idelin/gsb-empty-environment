package flowspec

import "testing"

func TestEvalORAndANDPrecedence(t *testing.T) {
	// Expression: port == 80 OR (port > 1024 AND port != 8080).
	// Encoded as: [EQ 80] [GT 1024] [AND NEQ 8080].
	ops := []Operand{
		Eq(Scalar(80, 2)),
		Gt(Scalar(1024, 2)),
		Neq(Scalar(8080, 2)).Anded(),
	}
	cases := []struct {
		port uint32
		want bool
	}{
		{80, true},
		{2048, true},  // >1024 and !=8080
		{8080, false}, // >1024 but ==8080 => second AND term false
		{22, false},   // neither term
	}
	for _, tc := range cases {
		if got := evalExpr(ops, tc.port); got != tc.want {
			t.Fatalf("evalExpr(%d) = %v, want %v", tc.port, got, tc.want)
		}
	}
}

func TestEvalNOTNegation(t *testing.T) {
	// DSCP != 0.
	ops := []Operand{Neq(Scalar(0, 1))}
	if evalExpr(ops, 0) {
		t.Fatal("DSCP 0 must not match NEQ 0")
	}
	if !evalExpr(ops, 46) {
		t.Fatal("DSCP 46 must match NEQ 0")
	}
}

func TestLTGTPacketLength(t *testing.T) {
	// length >= 100 AND length <= 1500 encoded GT/ LT with AND.
	ops := []Operand{
		Gt(Scalar(99, 2)),
		Lt(Scalar(1501, 2)).Anded(),
	}
	if !evalExpr(ops, 100) {
		t.Fatal("length 100 should be within range")
	}
	if evalExpr(ops, 1501) {
		t.Fatal("length 1501 should be outside range")
	}
	if evalExpr(ops, 50) {
		t.Fatal("length 50 should be outside range")
	}
}

func TestTCPFlagsMaskMatch(t *testing.T) {
	// Match packets where SYN is set and ACK is clear: (flags & (SYN|ACK)) == SYN.
	rule := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("0.0.0.0/0")),
		ScalarComponent(TypeTCPFlags,
			Match(Scalar(TCPFlagSyn, 2), Scalar(TCPFlagSyn|TCPFlagAck, 2)),
		),
	)
	synOnly := Packet{DstAddr: mustAddr("203.0.113.5"), IsTCP: true, TCPFlags: TCPFlagSyn}
	synAck := Packet{DstAddr: mustAddr("203.0.113.5"), IsTCP: true, TCPFlags: TCPFlagSyn | TCPFlagAck}
	if !rule.Match(synOnly) {
		t.Fatal("bare SYN must match SYN-only mask")
	}
	if rule.Match(synAck) {
		t.Fatal("SYN+ACK must not match SYN-only mask")
	}
}

func TestAnyPortMatchesSourceOrDestination(t *testing.T) {
	rule := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("0.0.0.0/0")),
		ScalarComponent(TypePort, Eq(Scalar(53, 2))),
	)
	src := Packet{DstAddr: mustAddr("198.51.100.1"), HasPorts: true, SrcPort: 53, DstPort: 40000}
	dst := Packet{DstAddr: mustAddr("198.51.100.1"), HasPorts: true, SrcPort: 40000, DstPort: 53}
	other := Packet{DstAddr: mustAddr("198.51.100.1"), HasPorts: true, SrcPort: 80, DstPort: 80}
	if !rule.Match(src) || !rule.Match(dst) {
		t.Fatal("any-port must match on either source or destination")
	}
	if rule.Match(other) {
		t.Fatal("unrelated ports must not match")
	}
}

func TestFullRuleMatchAllComponents(t *testing.T) {
	rule := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
		PrefixComponent(TypeSrcPrefix, MustPrefix("192.0.2.0/24")),
		ScalarComponent(TypeIPProtocol, Eq(Scalar(6, 1))),
		ScalarComponent(TypeDstPort, Eq(Scalar(443, 2))),
	)
	p := Packet{
		DstAddr:    mustAddr("10.5.6.7"),
		SrcAddr:    mustAddr("192.0.2.9"),
		IPProtocol: 6,
		HasPorts:   true,
		DstPort:    443,
		SrcPort:    51000,
	}
	if !rule.Match(p) {
		t.Fatal("fully matching packet should match")
	}
	p.IPProtocol = 17
	if rule.Match(p) {
		t.Fatal("changing protocol should break the match")
	}
}
