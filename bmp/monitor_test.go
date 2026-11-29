package bmp

import (
	"errors"
	"testing"
)

func ipv4Update(prefixes, withdrawn []Prefix, attrs ...BGPAttribute) *BGPMessage {
	builder := NewUpdateBuilder()
	for _, p := range prefixes {
		builder.AddNLRI(p)
	}
	for _, p := range withdrawn {
		builder.AddWithdrawn(p)
	}
	for _, attr := range attrs {
		builder.AddAttribute(attr)
	}
	msg, err := builder.Build()
	if err != nil {
		panic(err)
	}
	return msg
}

func TestRouteMonitoringRejectedBeforePeerUp(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	msg := routeMessage(ph, ipv4Update([]Prefix{v4Prefix("10.1.0.0", 24)}, nil,
		AttrOriginValue(0), AttrNextHopValue(v4Prefix("10.0.0.1", 32).IP)))
	err := mon.HandleMessage(msg)
	if !errors.Is(err, ErrPeerNotUp) {
		t.Fatalf("expected ErrPeerNotUp, got %v", err)
	}
	if mon.RouteCount(ph.Key(), ViewPrePolicyIn) != 0 {
		t.Fatal("route must not be installed before peer up")
	}
}

func TestMessagesRejectedBeforeInitiation(t *testing.T) {
	mon := NewMonitor()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	if err := mon.HandleMessage(testPeerUp(ph)); !errors.Is(err, ErrInvalidTransition) {
		t.Fatalf("peer up before initiation: %v", err)
	}
}

func TestViewIsolationWithdrawDoesNotLeak(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}
	attrs := []BGPAttribute{AttrOriginValue(0), AttrNextHopValue(v4Prefix("10.0.0.1", 32).IP)}
	prePH := ph
	postPH := ph
	postPH.Flags = PeerFlags(FlagL)

	announce := v4Prefix("10.1.0.0", 24)
	if err := mon.HandleMessage(routeMessage(prePH, ipv4Update([]Prefix{announce}, nil, attrs...))); err != nil {
		t.Fatal(err)
	}
	if err := mon.HandleMessage(routeMessage(postPH, ipv4Update([]Prefix{announce}, nil, attrs...))); err != nil {
		t.Fatal(err)
	}
	// A Post-Policy withdraw must never touch the Pre-Policy view.
	if err := mon.HandleMessage(routeMessage(postPH, ipv4Update(nil, []Prefix{announce}))); err != nil {
		t.Fatal(err)
	}
	if mon.RouteCount(ph.Key(), ViewPrePolicyIn) != 1 {
		t.Fatal("pre-policy route was incorrectly removed by post-policy withdraw")
	}
	if mon.RouteCount(ph.Key(), ViewPostPolicyIn) != 0 {
		t.Fatal("post-policy withdraw did not remove the route")
	}
}

func TestPeerDownAtomicClearAcrossAllViews(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}
	attrs := []BGPAttribute{AttrOriginValue(0), AttrNextHopValue(v4Prefix("10.0.0.1", 32).IP)}
	announce := v4Prefix("10.1.0.0", 24)

	pre := ph
	post := ph
	post.Flags = PeerFlags(FlagL)
	out := ph
	out.Flags = PeerFlags(FlagO)
	for _, header := range []PeerHeader{pre, post, out} {
		if err := mon.HandleMessage(routeMessage(header, ipv4Update([]Prefix{announce}, nil, attrs...))); err != nil {
			t.Fatal(err)
		}
	}
	eor, err := BuildEndOfRIB(AFIIPv4, SAFIUnicast)
	if err != nil {
		t.Fatal(err)
	}
	if err := mon.HandleMessage(routeMessage(pre, eor)); err != nil {
		t.Fatal(err)
	}

	down := &Message{PeerDown: &PeerDownNotification{
		Peer:   ph,
		Reason: PeerDownLocalNoNotification,
	}}
	if err := mon.HandleMessage(down); err != nil {
		t.Fatalf("peer down: %v", err)
	}
	key := ph.Key()
	for _, view := range []ViewType{ViewPrePolicyIn, ViewPostPolicyIn, ViewAdjRIBOut, ViewLocRIB} {
		if mon.RouteCount(key, view) != 0 {
			t.Fatalf("ghost route remains in view %s", view)
		}
	}
	if mon.IsEoR(key, ViewPrePolicyIn, EoRKey{AFI: AFIIPv4, SAFI: SAFIUnicast}) {
		t.Fatal("EoR marker must be cleared on peer down")
	}
	if mon.IsUp(key) {
		t.Fatal("peer must be down")
	}
	reason, ok := mon.DownReason(key)
	if !ok || reason != PeerDownLocalNoNotification {
		t.Fatalf("down reason = %d, ok = %v", reason, ok)
	}
	// Route monitoring after down must be rejected again.
	if err := mon.HandleMessage(routeMessage(pre, ipv4Update([]Prefix{announce}, nil, attrs...))); !errors.Is(err, ErrPeerNotUp) {
		t.Fatalf("post-down route: %v", err)
	}
}

func TestPeerDownReasonValidation(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}
	// Reason 3 requires a NOTIFICATION payload.
	invalid := &Message{PeerDown: &PeerDownNotification{Peer: ph, Reason: PeerDownRemoteNotification}}
	if err := mon.HandleMessage(invalid); !errors.Is(err, ErrInvalidReason) {
		t.Fatalf("missing notification: %v", err)
	}
	valid := &Message{PeerDown: &PeerDownNotification{
		Peer:         ph,
		Reason:       PeerDownRemoteNotification,
		Notification: BuildBGPNotification(4, 0, nil),
	}}
	if err := mon.HandleMessage(valid); err != nil {
		t.Fatalf("notification down: %v", err)
	}
}

func TestEoRSyncMarkers(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}
	v6EoR, err := BuildEndOfRIB(AFIIPv6, SAFIUnicast)
	if err != nil {
		t.Fatal(err)
	}
	if err := mon.HandleMessage(routeMessage(ph, v6EoR)); err != nil {
		t.Fatal(err)
	}
	if !mon.IsEoR(ph.Key(), ViewPrePolicyIn, EoRKey{AFI: AFIIPv6, SAFI: SAFIUnicast}) {
		t.Fatal("IPv6 EoR not recorded")
	}
	views := mon.EoRViews(ph.Key(), ViewPrePolicyIn)
	if len(views) != 1 || views[0].AFI != AFIIPv6 {
		t.Fatalf("EoR views = %+v", views)
	}
}

func TestLocRIBDoesNotRequirePeerUp(t *testing.T) {
	mon := monitorWithInitiation()
	ph := locRIBHeader(0)
	attrs := []BGPAttribute{AttrOriginValue(0), AttrNextHopValue(v4Prefix("10.0.0.1", 32).IP)}
	msg := routeMessage(ph, ipv4Update([]Prefix{v4Prefix("10.2.0.0", 24)}, nil, attrs...))
	if err := mon.HandleMessage(msg); err != nil {
		t.Fatalf("loc-rib route: %v", err)
	}
	if mon.RouteCount(ph.Key(), ViewLocRIB) != 1 {
		t.Fatal("loc-rib route not installed")
	}
}

func TestLocRIBFilteredFlagAccepted(t *testing.T) {
	mon := monitorWithInitiation()
	ph := locRIBHeader(PeerFlags(FlagF))
	view, err := ph.View()
	if err != nil || view != ViewLocRIB {
		t.Fatalf("view = %v, err = %v", view, err)
	}
	attrs := []BGPAttribute{AttrOriginValue(0), AttrNextHopValue(v4Prefix("10.0.0.1", 32).IP)}
	msg := routeMessage(ph, ipv4Update([]Prefix{v4Prefix("10.4.0.0", 16)}, nil, attrs...))
	raw, err := msg.Encode()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := Decode(raw)
	if err != nil {
		t.Fatalf("filtered loc-rib decode: %v", err)
	}
	if !decoded.RouteMonitor.Peer.Flags.Filtered() {
		t.Fatal("F flag lost during round trip")
	}
	if err := mon.HandleMessage(decoded); err != nil {
		t.Fatalf("filtered loc-rib route: %v", err)
	}
}

func TestAllFourViewsIsolated(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}
	attrs := []BGPAttribute{AttrOriginValue(0), AttrNextHopValue(v4Prefix("10.0.0.1", 32).IP)}
	prefix := v4Prefix("10.8.0.0", 24)
	headers := map[ViewType]PeerHeader{
		ViewPrePolicyIn:  ph,
		ViewPostPolicyIn: func() PeerHeader { p := ph; p.Flags = PeerFlags(FlagL); return p }(),
		ViewAdjRIBOut:    func() PeerHeader { p := ph; p.Flags = PeerFlags(FlagO); return p }(),
	}
	for view, header := range headers {
		if err := mon.HandleMessage(routeMessage(header, ipv4Update([]Prefix{prefix}, nil, attrs...))); err != nil {
			t.Fatalf("view %s: %v", view, err)
		}
	}
	loc := locRIBHeader(0)
	if err := mon.HandleMessage(routeMessage(loc, ipv4Update([]Prefix{prefix}, nil, attrs...))); err != nil {
		t.Fatal(err)
	}
	key := ph.Key()
	for _, view := range []ViewType{ViewPrePolicyIn, ViewPostPolicyIn, ViewAdjRIBOut} {
		if mon.RouteCount(key, view) != 1 {
			t.Fatalf("view %s count wrong", view)
		}
	}
	if mon.RouteCount(loc.Key(), ViewLocRIB) != 1 {
		t.Fatal("loc-rib count wrong")
	}
}
