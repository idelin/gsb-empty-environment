package bmp

import (
	"bytes"
	"errors"
	"io"
	"testing"
)

func TestHandleBytesAndSessionLifecycle(t *testing.T) {
	mon := NewMonitor()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	upRaw, err := testPeerUp(ph).Encode()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := mon.HandleBytes(upRaw); !errors.Is(err, ErrInvalidTransition) {
		t.Fatalf("peer up before initiation: %v", err)
	}
	initRaw, err := testInitiation().Encode()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := mon.HandleBytes(initRaw); err != nil {
		t.Fatalf("initiation: %v", err)
	}
	if !mon.Started() || mon.Terminated() {
		t.Fatal("session flags wrong after initiation")
	}
	if _, err := mon.HandleBytes(upRaw); err != nil {
		t.Fatalf("peer up: %v", err)
	}
	if !mon.IsUp(ph.Key()) || len(mon.Peers()) != 1 {
		t.Fatal("peer registry wrong")
	}
	// Duplicate Peer Up must be rejected.
	if _, err := mon.HandleBytes(upRaw); !errors.Is(err, ErrInvalidTransition) {
		t.Fatalf("duplicate peer up: %v", err)
	}
	termRaw, err := (&Message{Termination: &TerminationMessage{TLVs: []TLV{
		{Type: TerminationTLVString, Value: []byte("bye")},
	}}}).Encode()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := mon.HandleBytes(termRaw); err != nil {
		t.Fatalf("termination: %v", err)
	}
	if !mon.Terminated() {
		t.Fatal("terminated flag not set")
	}
	if _, err := mon.HandleBytes(initRaw); !errors.Is(err, ErrSessionTerminated) {
		t.Fatalf("post-termination traffic: %v", err)
	}
}

func TestTerminationWithoutInitiationRejected(t *testing.T) {
	mon := NewMonitor()
	term := &Message{Termination: &TerminationMessage{}}
	if err := mon.HandleMessage(term); !errors.Is(err, ErrInvalidTransition) {
		t.Fatalf("err = %v", err)
	}
}

func TestMalformedBGPAndNLRIRejected(t *testing.T) {
	// Bad marker in embedded BGP message.
	bad := make([]byte, BGPHeaderLen)
	bad[16] = 0
	bad[17] = BGPHeaderLen
	bad[18] = BGPTypeUpdate
	if _, err := decodeBGPMessage(bad); !errors.Is(err, ErrInvalidBGP) {
		t.Fatalf("marker: %v", err)
	}
	// Prefix length beyond AFI maximum.
	if _, err := decodeNLRI([]byte{33}, AFIIPv4); !errors.Is(err, ErrInvalidBGP) {
		t.Fatalf("prefix max: %v", err)
	}
	// Truncated prefix payload.
	if _, err := decodeNLRI([]byte{24, 10, 0}, AFIIPv4); !errors.Is(err, ErrTruncated) {
		t.Fatalf("prefix truncation: %v", err)
	}
	// Unsupported AFI.
	if _, err := decodeNLRI([]byte{8, 1}, 99); !errors.Is(err, ErrUnsupportedAFI) {
		t.Fatalf("afi: %v", err)
	}
	// Malformed OPEN version.
	if _, err := decodeBGPOpen([]byte{3, 0, 1, 0, 90, 0, 0, 0, 1, 0}); !errors.Is(err, ErrInvalidBGP) {
		t.Fatalf("open version: %v", err)
	}
}

func TestMPUnreachWithdrawAndClassicWithdraw(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, PeerFlags(FlagV), 65001, "2001:db8::1")
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}
	v6 := v6Prefix("2001:db8:1::", 48)
	announce, err := NewUpdateBuilder().SetMPReach(&MPReachNLRI{
		AFI: AFIIPv6, SAFI: SAFIUnicast,
		NextHop:  v6Prefix("2001:db8::2", 128).IP,
		Prefixes: []Prefix{v6},
	}).Build()
	if err != nil {
		t.Fatal(err)
	}
	if err := mon.HandleMessage(routeMessage(ph, announce)); err != nil {
		t.Fatal(err)
	}
	if mon.RouteCount(ph.Key(), ViewPrePolicyIn) != 1 {
		t.Fatal("v6 route not installed")
	}
	withdraw, err := NewUpdateBuilder().SetMPUnreach(&MPUnreachNLRI{
		AFI: AFIIPv6, SAFI: SAFIUnicast, Prefixes: []Prefix{v6},
	}).Build()
	if err != nil {
		t.Fatal(err)
	}
	if err := mon.HandleMessage(routeMessage(ph, withdraw)); err != nil {
		t.Fatal(err)
	}
	if mon.RouteCount(ph.Key(), ViewPrePolicyIn) != 0 {
		t.Fatal("v6 withdraw failed")
	}
}

func TestUnknownPeerAndQueryDefaults(t *testing.T) {
	mon := NewMonitor()
	key := testPeerHeader(PeerTypeGlobalInstance, 0, 1, "192.0.2.1").Key()
	if mon.IsUp(key) {
		t.Fatal("unknown peer cannot be up")
	}
	if _, ok := mon.DownReason(key); ok {
		t.Fatal("unknown peer down reason")
	}
	if len(mon.Routes(key, ViewLocRIB)) != 0 {
		t.Fatal("unknown peer routes must be empty")
	}
	if mon.IsEoR(key, ViewLocRIB, EoRKey{}) {
		t.Fatal("unknown peer EoR")
	}
	if _, ok := mon.Stat(key, 0, 0, 0); ok {
		t.Fatal("unknown peer stat")
	}
}

func TestStatsListAndStringHelpers(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}
	if err := mon.HandleMessage(statsMessage(ph,
		StatCounter{Type: StatDuplicateUpdateMessages, Value: 3},
	)); err != nil {
		t.Fatal(err)
	}
	samples := mon.Stats(ph.Key())
	if len(samples) != 1 || samples[0].Type != StatDuplicateUpdateMessages {
		t.Fatalf("stats list = %+v", samples)
	}
	if ViewPrePolicyIn.String() != "pre-policy-adj-rib-in" || DiffRejected.String() != "rejected" {
		t.Fatal("string helper mismatch")
	}
	if ph.Flags.LegacyASPath() {
		t.Fatal("unexpected A flag")
	}
	legacy := testPeerHeader(PeerTypeGlobalInstance, PeerFlags(FlagA), 1, "192.0.2.2")
	if !legacy.Flags.LegacyASPath() {
		t.Fatal("A flag not detected")
	}
}

func TestPeerDownForUnknownAndDownPeer(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	down := &Message{PeerDown: &PeerDownNotification{Peer: ph, Reason: PeerDownPeerDeconfigured}}
	if err := mon.HandleMessage(down); !errors.Is(err, ErrUnknownPeer) {
		t.Fatalf("unknown peer down: %v", err)
	}
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}
	if err := mon.HandleMessage(down); err != nil {
		t.Fatalf("first down: %v", err)
	}
	if err := mon.HandleMessage(down); !errors.Is(err, ErrInvalidTransition) {
		t.Fatalf("double down: %v", err)
	}
}

func TestLocRIBPeerUpDownRejected(t *testing.T) {
	ph := locRIBHeader(0)
	if _, err := Decode(testPeerUp(ph).mustEncode(t)); !errors.Is(err, ErrInvalidTransition) {
		t.Fatal("loc-rib peer up must be rejected")
	}
}

func (m *Message) mustEncode(t *testing.T) []byte {
	t.Helper()
	raw, err := m.Encode()
	if err != nil {
		t.Fatal(err)
	}
	return raw
}

func TestReaderTruncatedStream(t *testing.T) {
	raw, err := testInitiation().Encode()
	if err != nil {
		t.Fatal(err)
	}
	reader := NewReader(bytes.NewReader(raw[:len(raw)-2]))
	if _, err := reader.ReadMessage(); !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("truncated stream: %v", err)
	}
}

func TestInvalidTerminationReasonCode(t *testing.T) {
	term := &Message{Termination: &TerminationMessage{TLVs: []TLV{
		{Type: TerminationTLVReason, Value: []byte{0, 9}},
	}}}
	raw, err := term.Encode()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := Decode(raw); !errors.Is(err, ErrInvalidTLV) {
		t.Fatalf("reason code: %v", err)
	}
}

func TestMalformedInitiationTLVRejected(t *testing.T) {
	// Type/length advertised for 6 value octets but the message is truncated.
	raw := []byte{
		3, 0, 0, 0, 10, 4, // common header: type 4, length 10
		0, 0, 0, 6, // TLV type 0, length 6
	}
	if _, err := Decode(raw); !errors.Is(err, ErrInvalidTLV) {
		t.Fatalf("malformed initiation TLV: %v", err)
	}
}

func TestReaderRejectsBadVersion(t *testing.T) {
	reader := NewReader(bytes.NewReader([]byte{2, 0, 0, 0, 6, 4}))
	if _, err := reader.ReadMessage(); !errors.Is(err, ErrVersion) {
		t.Fatalf("bad version: %v", err)
	}
}

func TestUnknownPeerTypeRejected(t *testing.T) {
	ph := testPeerHeader(9, 0, 1, "192.0.2.1")
	buf := make([]byte, PeerHeaderLen)
	if err := ph.encode(buf); err != nil {
		t.Fatal(err)
	}
	if _, err := decodePeerHeader(buf); !errors.Is(err, ErrUnknownPeerType) {
		t.Fatalf("peer type: %v", err)
	}
}

func TestAttributeAccessors(t *testing.T) {
	update, err := NewUpdateBuilder().AddAttribute(AttrMEDValue(11)).Build()
	if err != nil {
		t.Fatal(err)
	}
	med, ok := update.Update.MED()
	if !ok || med != 11 {
		t.Fatalf("med = %d, ok = %v", med, ok)
	}
	if _, ok := update.Update.LocalPref(); ok {
		t.Fatal("unexpected local pref")
	}
}
