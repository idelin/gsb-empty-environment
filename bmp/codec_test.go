package bmp

import (
	"bytes"
	"errors"
	"testing"
)

func TestInitiationTerminationRoundTrip(t *testing.T) {
	init := &Message{Initiation: &InitiationMessage{TLVs: []TLV{
		{Type: InitiationTLVString, Value: []byte("hello")},
		{Type: InitiationTLVSysName, Value: []byte("router")},
	}}}
	raw, err := init.Encode()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := Decode(raw)
	if err != nil {
		t.Fatal(err)
	}
	if len(decoded.Initiation.TLVs) != 2 || string(decoded.Initiation.TLVs[0].Value) != "hello" {
		t.Fatalf("initiation round trip failed: %+v", decoded.Initiation)
	}

	term := &Message{Termination: &TerminationMessage{TLVs: []TLV{
		{Type: TerminationTLVReason, Value: []byte{byte(TermReasonAdminShutdown >> 8), byte(TermReasonAdminShutdown)}},
	}}}
	raw, err = term.Encode()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err = Decode(raw)
	if err != nil {
		t.Fatal(err)
	}
	if got := be.Uint16(decoded.Termination.TLVs[0].Value); got != TermReasonAdminShutdown {
		t.Fatalf("termination reason = %d", got)
	}
}

func TestMalformedTLVRejected(t *testing.T) {
	// Reason TLV with a single-octet value must be rejected.
	term := &Message{Termination: &TerminationMessage{TLVs: []TLV{
		{Type: TerminationTLVReason, Value: []byte{1}},
	}}}
	raw, err := term.Encode()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := Decode(raw); !errors.Is(err, ErrInvalidTLV) {
		t.Fatalf("bad TLV: %v", err)
	}
}

func TestPeerUpDownRouteRoundTrip(t *testing.T) {
	ph := testPeerHeader(PeerTypeGlobalInstance, PeerFlags(FlagV), 65001, "2001:db8::1")
	up := testPeerUp(ph)
	raw, err := up.Encode()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := Decode(raw)
	if err != nil {
		t.Fatal(err)
	}
	if decoded.PeerUp.RecvOpen.Type != BGPTypeOpen || !decoded.PeerUp.Peer.Flags.IPv6() {
		t.Fatalf("peer up round trip failed: %+v", decoded.PeerUp)
	}

	down := &Message{PeerDown: &PeerDownNotification{
		Peer:         ph,
		Reason:       PeerDownRemoteNotification,
		Notification: BuildBGPNotification(6, 1, []byte{1, 2, 3}),
	}}
	raw, err = down.Encode()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err = Decode(raw)
	if err != nil {
		t.Fatal(err)
	}
	if decoded.PeerDown.Notification.Type != BGPTypeNotification {
		t.Fatal("peer down notification round trip failed")
	}

	bgp := ipv4Update([]Prefix{v4Prefix("172.16.0.0", 16)}, nil,
		AttrOriginValue(2), AttrNextHopValue(v4Prefix("10.0.0.2", 32).IP))
	rm := routeMessage(ph, bgp)
	raw, err = rm.Encode()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err = Decode(raw)
	if err != nil {
		t.Fatal(err)
	}
	if len(decoded.RouteMonitor.BGP.Update.NLRI) != 1 {
		t.Fatal("route monitoring round trip failed")
	}
}

func TestIPv6MPRouteRoundTrip(t *testing.T) {
	ph := testPeerHeader(PeerTypeGlobalInstance, PeerFlags(FlagV)|PeerFlags(FlagO), 65001, "2001:db8::1")
	nh16 := v6Prefix("2001:db8::dead", 128).IP
	builder := NewUpdateBuilder().SetMPReach(&MPReachNLRI{
		AFI:      AFIIPv6,
		SAFI:     SAFIUnicast,
		NextHop:  nh16,
		Prefixes: []Prefix{v6Prefix("2001:db8:1::", 48)},
	})
	bgp, err := builder.Build()
	if err != nil {
		t.Fatal(err)
	}
	raw, err := routeMessage(ph, bgp).Encode()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := Decode(raw)
	if err != nil {
		t.Fatal(err)
	}
	view, err := decoded.RouteMonitor.Peer.View()
	if err != nil || view != ViewAdjRIBOut {
		t.Fatalf("view = %v, err = %v", view, err)
	}
	mp := decoded.RouteMonitor.BGP.Update.MPReach
	if mp == nil || len(mp.Prefixes) != 1 || mp.Prefixes[0].PrefixLen != 48 {
		t.Fatalf("MP reach round trip failed: %+v", mp)
	}
	nextHop, ok := decoded.RouteMonitor.BGP.Update.NextHop()
	if !ok || !nextHop.Equal(nh16) {
		t.Fatalf("next hop = %v, ok = %v", nextHop, ok)
	}
}

func TestReaderFramesMultipleMessages(t *testing.T) {
	first, err := testInitiation().Encode()
	if err != nil {
		t.Fatal(err)
	}
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	second, err := testPeerUp(ph).Encode()
	if err != nil {
		t.Fatal(err)
	}
	reader := NewReader(bytes.NewReader(append(first, second...)))
	m1, err := reader.ReadMessage()
	if err != nil || m1.Header.Type != MsgInitiation {
		t.Fatalf("first = %v, err = %v", m1, err)
	}
	m2, err := reader.ReadMessage()
	if err != nil || m2.Header.Type != MsgPeerUp {
		t.Fatalf("second = %v, err = %v", m2, err)
	}
}

func TestTrailingBytesRejected(t *testing.T) {
	raw, err := testInitiation().Encode()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := Decode(append(raw, 0)); !errors.Is(err, ErrLength) {
		t.Fatalf("trailing bytes: %v", err)
	}
}

func TestEmbeddedBGPValidation(t *testing.T) {
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	keepalive := BuildBGPKeepalive()
	raw, err := routeMessage(ph, keepalive).Encode()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := Decode(raw); !errors.Is(err, ErrInvalidBGPType) {
		t.Fatalf("non-update route monitoring: %v", err)
	}
}

func TestEmptyAndMultiplePayloads(t *testing.T) {
	if _, err := (&Message{}).Encode(); !errors.Is(err, ErrEmptyMessage) {
		t.Fatalf("empty: %v", err)
	}
	bad := &Message{Initiation: &InitiationMessage{}, Termination: &TerminationMessage{}}
	if _, err := bad.Encode(); !errors.Is(err, ErrMultiplePayloads) {
		t.Fatalf("multiple: %v", err)
	}
}
