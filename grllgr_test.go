package grllgr_test

import (
	"context"
	"errors"
	"net/netip"
	"testing"
	"time"

	grllgr "prescreen.local/ps-68c46bc6a3"
)

var testStart = time.Date(2026, time.December, 4, 0, 0, 0, 0, time.UTC)

func mustPrefix(t *testing.T, value string) netip.Prefix {
	t.Helper()
	prefix, err := netip.ParsePrefix(value)
	if err != nil {
		t.Fatalf("parse prefix %q: %v", value, err)
	}
	return prefix
}

func testPath(peerID, prefixString string, localPref uint32) grllgr.Path {
	prefix := netip.MustParsePrefix(prefixString)
	return grllgr.Path{
		Prefix:      prefix,
		Family:      grllgr.FamilyFromPrefix(prefix),
		PeerID:      peerID,
		PeerAS:      65000,
		RouterID:    1,
		LocalPref:   grllgr.Pointer(localPref),
		External:    true,
		Origin:      grllgr.OriginIGP,
		ASPath:      []uint32{65001},
		LearnedAt:   testStart,
		Communities: nil,
	}
}

func pathKey(peerID, prefixString string) grllgr.RouteKey {
	return grllgr.RouteKey{Prefix: netip.MustParsePrefix(prefixString), PeerID: peerID}
}

func addPeer(t *testing.T, manager *grllgr.Manager, config grllgr.PeerConfig) {
	t.Helper()
	if err := manager.AddPeer(config); err != nil {
		t.Fatalf("AddPeer(%s): %v", config.ID, err)
	}
}

func plainIPv4Caps() grllgr.Capabilities {
	family := grllgr.IPv4Unicast()
	return grllgr.Capabilities{
		Families: map[grllgr.Family]grllgr.FamilyCapabilities{
			family: {Family: family},
		},
	}
}

func grOnlyIPv4Caps() grllgr.Capabilities {
	return grllgr.GROnlyCapabilities(10*time.Second, true, grllgr.IPv4Unicast())
}

func grLLGRIPv4Caps(staleTime time.Duration) grllgr.Capabilities {
	caps := grllgr.GROnlyCapabilities(10*time.Second, true, grllgr.IPv4Unicast())
	return grllgr.WithLLGR(caps, grllgr.IPv4Unicast(), staleTime)
}

func mustRoute(t *testing.T, manager *grllgr.Manager, peerID, prefixString string) grllgr.Route {
	t.Helper()
	route, ok := manager.RIB().Get(pathKey(peerID, prefixString))
	if !ok {
		t.Fatalf("route %s@%s not found", prefixString, peerID)
	}
	return route
}

func assertNoRoute(t *testing.T, manager *grllgr.Manager, peerID, prefixString string) {
	t.Helper()
	if route, ok := manager.RIB().Get(pathKey(peerID, prefixString)); ok {
		t.Fatalf("route %s@%s should be removed, got state=%s communities=%v",
			prefixString, peerID, route.State, route.Path.Communities)
	}
}

func mustBest(t *testing.T, manager *grllgr.Manager, prefixString string) grllgr.Route {
	t.Helper()
	route, ok := manager.Best(mustPrefix(t, prefixString))
	if !ok {
		t.Fatalf("no best route for %s", prefixString)
	}
	return route
}

func familyStatus(t *testing.T, manager *grllgr.Manager, peerID string, family grllgr.Family) grllgr.FamilyStatus {
	t.Helper()
	status, ok := manager.PeerStatus(peerID)
	if !ok {
		t.Fatalf("peer %s not found", peerID)
	}
	for _, candidate := range status.Families {
		if candidate.Family == family {
			return candidate
		}
	}
	t.Fatalf("family %s not found for peer %s", family, peerID)
	return grllgr.FamilyStatus{}
}

func findChange(changes []grllgr.Change, changeType grllgr.ChangeType, peerID, prefixString, reason string) (grllgr.Change, bool) {
	prefix := netip.MustParsePrefix(prefixString)
	for _, change := range changes {
		if change.Type != changeType || change.PeerID != peerID || change.Prefix != prefix {
			continue
		}
		if reason != "" && change.Reason != reason {
			continue
		}
		return change, true
	}
	return grllgr.Change{}, false
}

func assertChange(t *testing.T, changes []grllgr.Change, changeType grllgr.ChangeType, peerID, prefixString, reason string) {
	t.Helper()
	if _, ok := findChange(changes, changeType, peerID, prefixString, reason); !ok {
		t.Fatalf("expected change %s for %s@%s [%s], got %+v",
			changeType, prefixString, peerID, reason, changes)
	}
}

func assertNoChange(t *testing.T, changes []grllgr.Change, changeType grllgr.ChangeType, peerID, prefixString, reason string) {
	t.Helper()
	if change, ok := findChange(changes, changeType, peerID, prefixString, reason); ok {
		t.Fatalf("unexpected change %+v", change)
	}
}

func TestComparePathsAppliesRFC9494DepressionFirst(t *testing.T) {
	freshLowLocalPref := testPath("fresh", "10.0.0.0/24", 100)
	freshLowLocalPref.RouterID = 2

	llgrHighLocalPref := testPath("llgr", "10.0.0.0/24", 10000)
	llgrHighLocalPref.RouterID = 1
	llgrHighLocalPref.Communities = []grllgr.Community{grllgr.CommunityLLGRStale}

	if comparison := grllgr.ComparePaths(freshLowLocalPref, llgrHighLocalPref); comparison >= 0 {
		t.Fatalf("fresh LP100 must beat LLGR LP10000, compare=%d", comparison)
	}
	if comparison := grllgr.ComparePaths(llgrHighLocalPref, freshLowLocalPref); comparison <= 0 {
		t.Fatalf("LLGR LP10000 must lose to fresh LP100, compare=%d", comparison)
	}

	best, ok := grllgr.SelectBestPaths([]grllgr.Path{llgrHighLocalPref, freshLowLocalPref})
	if !ok || best.PeerID != "fresh" {
		t.Fatalf("SelectBestPaths = %q, ok=%v", best.PeerID, ok)
	}

	lifecycleLLGR := grllgr.Route{
		Path:  testPath("state-llgr", "10.0.0.0/24", 9999),
		State: grllgr.StateLLGRStale,
	}
	freshRoute := grllgr.Route{Path: freshLowLocalPref}
	if comparison := grllgr.CompareRoutes(freshRoute, lifecycleLLGR); comparison >= 0 {
		t.Fatalf("lifecycle LLGR state must be depressed, compare=%d", comparison)
	}

	noLLGR := testPath("no-llgr", "10.0.1.0/24", 1000)
	noLLGR.Communities = []grllgr.Community{grllgr.CommunityNoLLGR}
	plain := testPath("plain", "10.0.1.0/24", 100)
	if comparison := grllgr.ComparePaths(noLLGR, plain); comparison >= 0 {
		t.Fatalf("NO_LLGR is a retention marker and must not depress selection, compare=%d", comparison)
	}
}

func TestNegotiateCapabilitiesIsFamilyIndependent(t *testing.T) {
	ipv4 := grllgr.IPv4Unicast()
	ipv6 := grllgr.IPv6Unicast()
	local := grllgr.Capabilities{
		RestartTime: 12 * time.Second,
		Families: map[grllgr.Family]grllgr.FamilyCapabilities{
			ipv4: {
				Family: ipv4,
				GR:     grllgr.GRFamilyCapabilities{Capable: true, ForwardingState: true},
				LLGR:   grllgr.LLGRFamilyCapabilities{Capable: true, StaleTime: 90 * time.Second},
			},
			ipv6: {
				Family: ipv6,
				GR:     grllgr.GRFamilyCapabilities{Capable: true, ForwardingState: true},
			},
		},
	}
	remote := grllgr.Capabilities{
		RestartTime: 10 * time.Second,
		Families: map[grllgr.Family]grllgr.FamilyCapabilities{
			ipv4: {
				Family: ipv4,
				GR:     grllgr.GRFamilyCapabilities{Capable: true, ForwardingState: true},
				LLGR:   grllgr.LLGRFamilyCapabilities{Capable: true, StaleTime: 45 * time.Second},
			},
			ipv6: {
				Family: ipv6,
				GR:     grllgr.GRFamilyCapabilities{Capable: true, ForwardingState: false},
			},
			grllgr.Family{AFI: 99, SAFI: 1}: {Family: grllgr.Family{AFI: 99, SAFI: 1}},
		},
	}

	negotiated := grllgr.NegotiateCapabilities(local, remote)
	gotIPv4, ok := negotiated.Families[ipv4]
	if !ok {
		t.Fatal("IPv4 family missing from negotiation")
	}
	if !gotIPv4.GR.Capable || !gotIPv4.GR.ForwardingState || !gotIPv4.LLGR.Capable {
		t.Fatalf("IPv4 negotiation mismatch: %+v", gotIPv4)
	}
	if gotIPv4.LLGR.StaleTime != 45*time.Second {
		t.Fatalf("IPv4 LLGR stale time = %s, want remote advertised 45s", gotIPv4.LLGR.StaleTime)
	}
	gotIPv6, ok := negotiated.Families[ipv6]
	if !ok || !gotIPv6.GR.Capable || gotIPv6.GR.ForwardingState || gotIPv6.LLGR.Capable {
		t.Fatalf("IPv6 negotiation mismatch: %+v, ok=%v", gotIPv6, ok)
	}
	if _, ok := negotiated.Families[grllgr.Family{AFI: 99, SAFI: 1}]; ok {
		t.Fatal("family not advertised by local side must not be negotiated")
	}
}

func TestMixedSelectionEORAndDeferralCleanupNoResidual(t *testing.T) {
	clock := grllgr.NewFakeClock(testStart)
	manager := grllgr.NewManager(
		grllgr.WithClock(clock),
		grllgr.WithTimerDefaults(10*time.Second, 60*time.Second, 30*time.Second),
	)

	const (
		freshPeer = "fresh-backup"
		grPeer    = "gr-only"
		llgrPeer  = "llgr-restart"
	)
	addPeer(t, manager, grllgr.PeerConfig{ID: freshPeer, Capabilities: plainIPv4Caps()})
	addPeer(t, manager, grllgr.PeerConfig{ID: grPeer, Capabilities: grOnlyIPv4Caps()})
	addPeer(t, manager, grllgr.PeerConfig{
		ID:           llgrPeer,
		Capabilities: grLLGRIPv4Caps(60 * time.Second),
	})

	for _, peerID := range []string{freshPeer, grPeer, llgrPeer} {
		if _, err := manager.SessionUp(peerID); err != nil {
			t.Fatalf("SessionUp(%s): %v", peerID, err)
		}
	}

	initialPaths := []grllgr.Path{
		testPath(freshPeer, "10.0.0.0/24", 100),
		testPath(grPeer, "10.0.0.0/24", 300),
		testPath(llgrPeer, "10.0.0.0/24", 500),
		testPath(freshPeer, "10.0.1.0/24", 100),
		withCommunities(testPath(llgrPeer, "10.0.1.0/24", 500), grllgr.CommunityNoLLGR),
		testPath(freshPeer, "10.0.2.0/24", 100),
		testPath(llgrPeer, "10.0.2.0/24", 500),
		testPath(freshPeer, "10.0.3.0/24", 100),
		testPath(llgrPeer, "10.0.3.0/24", 500),
	}
	for _, path := range initialPaths {
		if _, err := manager.UpsertRoute(path); err != nil {
			t.Fatalf("UpsertRoute(%s@%s): %v", path.Prefix, path.PeerID, err)
		}
	}

	if best := mustBest(t, manager, "10.0.0.0/24"); best.Path.PeerID != llgrPeer {
		t.Fatalf("initial best = %s, want %s", best.Path.PeerID, llgrPeer)
	}

	dropEvent := grllgr.DropEvent{
		Reason:          grllgr.DropTCPReset,
		ForwardingState: map[grllgr.Family]bool{grllgr.IPv4Unicast(): true},
	}
	grDrop, err := manager.SessionDown(grPeer, dropEvent)
	if err != nil {
		t.Fatalf("SessionDown(%s): %v", grPeer, err)
	}
	llgrDrop, err := manager.SessionDown(llgrPeer, dropEvent)
	if err != nil {
		t.Fatalf("SessionDown(%s): %v", llgrPeer, err)
	}
	assertChange(t, grDrop, grllgr.ChangeRouteMarkedStale, grPeer, "10.0.0.0/24", "")
	assertChange(t, llgrDrop, grllgr.ChangeRouteMarkedStale, llgrPeer, "10.0.1.0/24", "")

	if route := mustRoute(t, manager, grPeer, "10.0.0.0/24"); route.State != grllgr.StateGRStale {
		t.Fatalf("GR peer state = %s, want gr-stale", route.State)
	}
	if route := mustRoute(t, manager, llgrPeer, "10.0.0.0/24"); route.State != grllgr.StateGRStale {
		t.Fatalf("LLGR peer state immediately after drop = %s, want gr-stale", route.State)
	}
	if status := familyStatus(t, manager, grPeer, grllgr.IPv4Unicast()); status.Phase != grllgr.PhaseGRStale {
		t.Fatalf("GR peer phase = %s, want gr-stale", status.Phase)
	}
	if best := mustBest(t, manager, "10.0.0.0/24"); best.Path.PeerID != llgrPeer || best.State != grllgr.StateGRStale {
		t.Fatalf("phase-one best = %s/%s, want high-LP GR Stale %s", best.Path.PeerID, best.State, llgrPeer)
	}

	if changes := manager.Advance(9 * time.Second); len(changes) != 0 {
		t.Fatalf("no timer should fire before RestartTimer deadline, got %+v", changes)
	}
	if route := mustRoute(t, manager, llgrPeer, "10.0.0.0/24"); route.State != grllgr.StateGRStale {
		t.Fatalf("route changed early: state=%s", route.State)
	}

	expiry := manager.Advance(time.Second)
	assertChange(t, expiry, grllgr.ChangeRoutePromotedLLGR, llgrPeer, "10.0.0.0/24", "")
	assertChange(t, expiry, grllgr.ChangeRoutePromotedLLGR, llgrPeer, "10.0.2.0/24", "")
	assertChange(t, expiry, grllgr.ChangeRoutePromotedLLGR, llgrPeer, "10.0.3.0/24", "")
	assertChange(t, expiry, grllgr.ChangeRoutePurged, grPeer, "10.0.0.0/24", grllgr.ReasonLLGRUnavailable)
	assertChange(t, expiry, grllgr.ChangeRoutePurged, llgrPeer, "10.0.1.0/24", grllgr.ReasonNOLLGR)

	llgrRoute := mustRoute(t, manager, llgrPeer, "10.0.0.0/24")
	if llgrRoute.State != grllgr.StateLLGRStale || !llgrRoute.Path.HasCommunity(grllgr.CommunityLLGRStale) {
		t.Fatalf("LLGR route not marked with community: state=%s communities=%v",
			llgrRoute.State, llgrRoute.Path.Communities)
	}
	assertNoRoute(t, manager, grPeer, "10.0.0.0/24")
	assertNoRoute(t, manager, llgrPeer, "10.0.1.0/24")

	for _, prefixString := range []string{"10.0.0.0/24", "10.0.1.0/24", "10.0.2.0/24", "10.0.3.0/24"} {
		if best := mustBest(t, manager, prefixString); best.Path.PeerID != freshPeer {
			t.Fatalf("after LLGR promotion best %s = %s, want fresh %s",
				prefixString, best.Path.PeerID, freshPeer)
		}
	}

	if changes := manager.Advance(10 * time.Second); len(changes) != 0 {
		t.Fatalf("LLGR window and deferral should not expire at t+20s, got %+v", changes)
	}

	reconnectChanges, err := manager.SessionUp(llgrPeer)
	if err != nil {
		t.Fatalf("SessionUp reconnect: %v", err)
	}
	_ = reconnectChanges
	status := familyStatus(t, manager, llgrPeer, grllgr.IPv4Unicast())
	if status.Phase != grllgr.PhaseReconcile || status.EORReceived {
		t.Fatalf("reconnect status = %+v, want selection-deferral without EOR", status)
	}
	if want := testStart.Add(50 * time.Second); !status.DeferralDeadline.Equal(want) {
		t.Fatalf("deferral deadline = %s, want %s", status.DeferralDeadline, want)
	}

	clock.Advance(time.Second)
	refreshed := testPath(llgrPeer, "10.0.0.0/24", 200)
	refreshed.LearnedAt = clock.Now()
	if _, err := manager.UpsertRoute(refreshed); err != nil {
		t.Fatalf("refreshed UpsertRoute: %v", err)
	}

	clock.Advance(time.Second)
	withdrawChanges, err := manager.WithdrawRoute(mustPrefix(t, "10.0.2.0/24"), llgrPeer)
	if err != nil {
		t.Fatalf("partial withdrawal: %v", err)
	}
	assertChange(t, withdrawChanges, grllgr.ChangeRouteWithdrawn, llgrPeer, "10.0.2.0/24", grllgr.ReasonExplicitWithdraw)

	cleanup := manager.Advance(28 * time.Second)
	assertChange(t, cleanup, grllgr.ChangeRoutePurged, llgrPeer, "10.0.3.0/24", grllgr.ReasonDeferralTimeout)
	assertNoChange(t, cleanup, grllgr.ChangeRoutePurged, llgrPeer, "10.0.0.0/24", "")

	llgrRoutes := manager.RIB().RoutesForPeer(llgrPeer)
	if len(llgrRoutes) != 1 || llgrRoutes[0].Path.Prefix.String() != "10.0.0.0/24" {
		t.Fatalf("LLGR peer routes after reconciliation = %+v, want only refreshed 10.0.0.0/24", llgrRoutes)
	}
	refreshedRoute := mustRoute(t, manager, llgrPeer, "10.0.0.0/24")
	if refreshedRoute.State != grllgr.StateFresh || refreshedRoute.RefreshGeneration != 2 {
		t.Fatalf("refreshed route lifecycle mismatch: %+v", refreshedRoute)
	}
	if refreshedRoute.Path.HasCommunity(grllgr.CommunityLLGRStale) {
		t.Fatalf("refreshed route retained injected LLGR_STALE community: %v", refreshedRoute.Path.Communities)
	}
	for _, prefixString := range []string{"10.0.1.0/24", "10.0.2.0/24", "10.0.3.0/24"} {
		assertNoRoute(t, manager, llgrPeer, prefixString)
	}
	if routes := manager.RIB().RoutesForPeer(grPeer); len(routes) != 0 {
		t.Fatalf("GR-only peer should have no routes after RestartTimer expiry: %+v", routes)
	}

	expectedBest := map[string]string{
		"10.0.0.0/24": llgrPeer,
		"10.0.1.0/24": freshPeer,
		"10.0.2.0/24": freshPeer,
		"10.0.3.0/24": freshPeer,
	}
	for prefixString, wantPeer := range expectedBest {
		if best := mustBest(t, manager, prefixString); best.Path.PeerID != wantPeer {
			t.Fatalf("final best %s = %s, want %s", prefixString, best.Path.PeerID, wantPeer)
		}
	}

	lateEOR, err := manager.EndOfRIB(llgrPeer)
	if err != nil {
		t.Fatalf("late EndOfRIB: %v", err)
	}
	if len(lateEOR) != 0 {
		t.Fatalf("late EOR after timer reconciliation must be idempotent, got %+v", lateEOR)
	}
	if later := manager.Advance(time.Hour); len(later) != 0 {
		t.Fatalf("no timer changes should remain after reconciliation, got %+v", later)
	}

	for _, route := range manager.Snapshot() {
		if route.State == grllgr.StateGRStale || route.State == grllgr.StateLLGRStale {
			t.Fatalf("residual stale route %s with state %s", route.Key(), route.State)
		}
	}
}

func TestEORReconcilesImmediatelyBeforeDeferralTimer(t *testing.T) {
	clock := grllgr.NewFakeClock(testStart)
	manager := grllgr.NewManager(
		grllgr.WithClock(clock),
		grllgr.WithTimerDefaults(10*time.Second, 60*time.Second, 30*time.Second),
	)
	peerID := "eor-peer"
	addPeer(t, manager, grllgr.PeerConfig{ID: peerID, Capabilities: grLLGRIPv4Caps(60 * time.Second)})
	if _, err := manager.SessionUp(peerID); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.UpsertRoute(testPath(peerID, "20.0.0.0/24", 100)); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.UpsertRoute(testPath(peerID, "20.0.1.0/24", 100)); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.SessionDown(peerID, grllgr.DropEvent{
		Reason:          grllgr.DropKeepaliveTimeout,
		ForwardingState: map[grllgr.Family]bool{grllgr.IPv4Unicast(): true},
	}); err != nil {
		t.Fatal(err)
	}
	if changes := manager.Advance(10 * time.Second); len(changes) == 0 {
		t.Fatal("expected GR -> LLGR promotion changes")
	}

	clock.Advance(5 * time.Second)
	if _, err := manager.SessionUp(peerID); err != nil {
		t.Fatal(err)
	}
	refreshed := testPath(peerID, "20.0.0.0/24", 120)
	if _, err := manager.UpsertRoute(refreshed); err != nil {
		t.Fatal(err)
	}

	eorChanges, err := manager.EndOfRIB(peerID, grllgr.IPv4Unicast())
	if err != nil {
		t.Fatalf("EndOfRIB: %v", err)
	}
	assertChange(t, eorChanges, grllgr.ChangeRoutePurged, peerID, "20.0.1.0/24", grllgr.ReasonEORExhausted)
	assertNoRoute(t, manager, peerID, "20.0.1.0/24")
	if route := mustRoute(t, manager, peerID, "20.0.0.0/24"); route.State != grllgr.StateFresh {
		t.Fatalf("refreshed route state = %s, want fresh", route.State)
	}
	status := familyStatus(t, manager, peerID, grllgr.IPv4Unicast())
	if status.Phase != grllgr.PhaseUp || !status.EORReceived || !status.DeferralDeadline.IsZero() {
		t.Fatalf("EOR status = %+v, want up with cleared deferral", status)
	}

	if changes := manager.Advance(100 * time.Second); len(changes) != 0 {
		t.Fatalf("EOR reconciliation must make later timers idle, got %+v", changes)
	}
}

func TestLLGRWindowTimerPurgesUnreconnectedRoutes(t *testing.T) {
	clock := grllgr.NewFakeClock(testStart)
	manager := grllgr.NewManager(
		grllgr.WithClock(clock),
		grllgr.WithTimerDefaults(10*time.Second, 20*time.Second, 30*time.Second),
	)
	peerID := "llgr-window"
	addPeer(t, manager, grllgr.PeerConfig{ID: peerID, Capabilities: grLLGRIPv4Caps(0)})
	if _, err := manager.SessionUp(peerID); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.UpsertRoute(testPath(peerID, "30.0.0.0/24", 100)); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.SessionDown(peerID, grllgr.DropEvent{
		ForwardingState: map[grllgr.Family]bool{grllgr.IPv4Unicast(): true},
	}); err != nil {
		t.Fatal(err)
	}
	if changes := manager.Advance(10 * time.Second); len(changes) == 0 {
		t.Fatal("expected promotion at RestartTimer expiry")
	}
	if route := mustRoute(t, manager, peerID, "30.0.0.0/24"); route.State != grllgr.StateLLGRStale {
		t.Fatalf("state = %s, want LLGR stale", route.State)
	}
	if changes := manager.Advance(19 * time.Second); len(changes) != 0 {
		t.Fatalf("LLGR window has one second remaining, got %+v", changes)
	}
	if route, ok := manager.RIB().Get(pathKey(peerID, "30.0.0.0/24")); !ok || route.State != grllgr.StateLLGRStale {
		t.Fatalf("route should remain in LLGR window: ok=%v route=%+v", ok, route)
	}

	expiry := manager.Advance(time.Second)
	assertChange(t, expiry, grllgr.ChangeRoutePurged, peerID, "30.0.0.0/24", grllgr.ReasonLLGRTimerExpired)
	assertNoRoute(t, manager, peerID, "30.0.0.0/24")
	if status := familyStatus(t, manager, peerID, grllgr.IPv4Unicast()); status.Phase != grllgr.PhaseExpired {
		t.Fatalf("phase = %s, want expired", status.Phase)
	}
}

func TestPerFamilyForwardingStateAndLLGRIndependence(t *testing.T) {
	clock := grllgr.NewFakeClock(testStart)
	manager := grllgr.NewManager(
		grllgr.WithClock(clock),
		grllgr.WithTimerDefaults(10*time.Second, 60*time.Second, 30*time.Second),
	)
	peerID := "dual-family"
	ipv4 := grllgr.IPv4Unicast()
	ipv6 := grllgr.IPv6Unicast()
	caps := grllgr.Capabilities{Families: map[grllgr.Family]grllgr.FamilyCapabilities{
		ipv4: {
			Family: ipv4,
			GR:     grllgr.GRFamilyCapabilities{Capable: true, ForwardingState: true},
			LLGR:   grllgr.LLGRFamilyCapabilities{Capable: true, StaleTime: 60 * time.Second},
		},
		ipv6: {
			Family: ipv6,
			GR:     grllgr.GRFamilyCapabilities{Capable: true, ForwardingState: true},
		},
	}}
	addPeer(t, manager, grllgr.PeerConfig{ID: peerID, Capabilities: caps})
	if _, err := manager.SessionUp(peerID); err != nil {
		t.Fatal(err)
	}

	ipv4Path := testPath(peerID, "198.51.100.0/24", 100)
	ipv6Path := testPath(peerID, "2001:db8::/64", 100)
	if _, err := manager.UpsertRoute(ipv4Path); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.UpsertRoute(ipv6Path); err != nil {
		t.Fatal(err)
	}

	changes, err := manager.SessionDown(peerID, grllgr.DropEvent{
		Reason: grllgr.DropTCPReset,
		ForwardingState: map[grllgr.Family]bool{
			ipv4: true,
			ipv6: false,
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	assertChange(t, changes, grllgr.ChangeRouteMarkedStale, peerID, "198.51.100.0/24", "")
	assertChange(t, changes, grllgr.ChangeRoutePurged, peerID, "2001:db8::/64", grllgr.ReasonForwardingStateInvalid)
	assertNoRoute(t, manager, peerID, "2001:db8::/64")
	if status := familyStatus(t, manager, peerID, ipv6); status.Phase != grllgr.PhaseDown {
		t.Fatalf("IPv6 phase = %s, want down after invalid F state", status.Phase)
	}

	expiry := manager.Advance(10 * time.Second)
	assertChange(t, expiry, grllgr.ChangeRoutePromotedLLGR, peerID, "198.51.100.0/24", "")
	if route := mustRoute(t, manager, peerID, "198.51.100.0/24"); route.State != grllgr.StateLLGRStale {
		t.Fatalf("IPv4 state = %s, want LLGR stale", route.State)
	}
	if status := familyStatus(t, manager, peerID, ipv4); status.Phase != grllgr.PhaseLLGRStale {
		t.Fatalf("IPv4 phase = %s, want llgr-stale", status.Phase)
	}
}

func TestLLGRTimerContinuesAfterReconnectBeforeEOR(t *testing.T) {
	clock := grllgr.NewFakeClock(testStart)
	manager := grllgr.NewManager(
		grllgr.WithClock(clock),
		grllgr.WithTimerDefaults(10*time.Second, 20*time.Second, 30*time.Second),
	)
	peerID := "llgr-reconnect-timer"
	addPeer(t, manager, grllgr.PeerConfig{ID: peerID, Capabilities: grLLGRIPv4Caps(0)})
	if _, err := manager.SessionUp(peerID); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.UpsertRoute(testPath(peerID, "31.0.0.0/24", 100)); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.SessionDown(peerID, grllgr.DropEvent{
		ForwardingState: map[grllgr.Family]bool{grllgr.IPv4Unicast(): true},
	}); err != nil {
		t.Fatal(err)
	}
	if changes := manager.Advance(10 * time.Second); len(changes) == 0 {
		t.Fatal("expected GR expiry promotion")
	}

	clock.Advance(5 * time.Second)
	if _, err := manager.SessionUp(peerID); err != nil {
		t.Fatal(err)
	}
	status := familyStatus(t, manager, peerID, grllgr.IPv4Unicast())
	if status.Phase != grllgr.PhaseReconcile {
		t.Fatalf("phase after reconnect = %s, want selection-deferral", status.Phase)
	}

	changes := manager.Advance(15 * time.Second)
	assertChange(t, changes, grllgr.ChangeRoutePurged, peerID, "31.0.0.0/24", grllgr.ReasonLLGRTimerExpired)
	assertNoRoute(t, manager, peerID, "31.0.0.0/24")
	status = familyStatus(t, manager, peerID, grllgr.IPv4Unicast())
	if status.Phase != grllgr.PhaseReconcile {
		t.Fatalf("LLGR timer purge during EOR wait should retain reconciliation phase, got %s", status.Phase)
	}

	if _, err := manager.EndOfRIB(peerID); err != nil {
		t.Fatal(err)
	}
	status = familyStatus(t, manager, peerID, grllgr.IPv4Unicast())
	if status.Phase != grllgr.PhaseUp {
		t.Fatalf("EOR after LLGR expiry phase = %s, want up", status.Phase)
	}
}

func TestManagerRunStopsOnContextCancel(t *testing.T) {
	manager := grllgr.NewManager()
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if err := manager.Run(ctx, time.Millisecond); !errors.Is(err, context.Canceled) {
		t.Fatalf("Run error = %v, want context.Canceled", err)
	}
}

func withCommunities(path grllgr.Path, communities ...grllgr.Community) grllgr.Path {
	path.Communities = append([]grllgr.Community(nil), communities...)
	return path
}

func TestComparePathsUsesOrdinaryBGPAttributesWhenNotLLGR(t *testing.T) {
	base := testPath("peer-a", "10.0.0.0/24", 100)
	higherLocalPref := testPath("peer-b", "10.0.0.0/24", 200)
	if comparison := grllgr.ComparePaths(higherLocalPref, base); comparison >= 0 {
		t.Fatalf("higher Local Pref should win, compare=%d", comparison)
	}

	shorterASPath := testPath("peer-a", "10.0.1.0/24", 100)
	shorterASPath.ASPath = []uint32{65001}
	longerASPath := testPath("peer-b", "10.0.1.0/24", 100)
	longerASPath.ASPath = []uint32{65001, 65002}
	if comparison := grllgr.ComparePaths(shorterASPath, longerASPath); comparison >= 0 {
		t.Fatalf("shorter AS path should win, compare=%d", comparison)
	}

	external := testPath("peer-a", "10.0.2.0/24", 100)
	internal := testPath("peer-b", "10.0.2.0/24", 100)
	internal.External = false
	if comparison := grllgr.ComparePaths(external, internal); comparison >= 0 {
		t.Fatalf("eBGP path should beat iBGP path after earlier ties, compare=%d", comparison)
	}
}

func TestRIBStoreCopiesAndSelects(t *testing.T) {
	rib := grllgr.NewRIB()
	first := grllgr.Route{Path: testPath("a", "10.1.0.0/24", 100), State: grllgr.StateFresh}
	second := grllgr.Route{Path: testPath("b", "10.1.0.0/24", 200), State: grllgr.StateFresh}

	storedFirst := rib.Upsert(first)
	rib.Upsert(second)
	if rib.Len() != 2 {
		t.Fatalf("RIB Len = %d, want 2", rib.Len())
	}

	storedFirst.Path.Communities = append(storedFirst.Path.Communities, grllgr.CommunityNoLLGR)
	got, ok := rib.Get(first.Key())
	if !ok || got.Path.HasCommunity(grllgr.CommunityNoLLGR) {
		t.Fatalf("Upsert/Get must use defensive copies: got=%+v ok=%v", got, ok)
	}

	best, ok := rib.Best(mustPrefix(t, "10.1.0.0/24"))
	if !ok || best.Path.PeerID != "b" {
		t.Fatalf("RIB Best = %q ok=%v, want b", best.Path.PeerID, ok)
	}
	if bestMap := rib.BestByPrefix(); bestMap[mustPrefix(t, "10.1.0.0/24")].Path.PeerID != "b" {
		t.Fatalf("BestByPrefix mismatch: %+v", bestMap)
	}
	if removed, ok := rib.Remove(first.Key()); !ok || removed.Path.PeerID != "a" {
		t.Fatalf("Remove = %+v ok=%v", removed, ok)
	}
	if rib.Len() != 1 {
		t.Fatalf("RIB Len after remove = %d, want 1", rib.Len())
	}
}

func TestManagerValidationAndPeerRemoval(t *testing.T) {
	manager := grllgr.NewManager()

	if err := manager.AddPeer(grllgr.PeerConfig{ID: ""}); err == nil {
		t.Fatal("empty peer ID must fail")
	}
	config := grllgr.PeerConfig{ID: "peer", Capabilities: plainIPv4Caps()}
	if err := manager.AddPeer(config); err != nil {
		t.Fatal(err)
	}
	if err := manager.AddPeer(config); !errors.Is(err, grllgr.ErrPeerExists) {
		t.Fatalf("duplicate AddPeer error = %v, want ErrPeerExists", err)
	}
	if _, err := manager.SessionUp("missing"); !errors.Is(err, grllgr.ErrUnknownPeer) {
		t.Fatalf("SessionUp unknown error = %v", err)
	}
	if _, err := manager.SessionDown("peer", grllgr.DropEvent{}); !errors.Is(err, grllgr.ErrInvalidTransition) {
		t.Fatalf("SessionDown before up error = %v", err)
	}
	if _, err := manager.UpsertRoute(testPath("peer", "1.1.1.1/32", 100)); !errors.Is(err, grllgr.ErrSessionNotConnected) {
		t.Fatalf("Upsert before up error = %v", err)
	}
	if _, err := manager.WithdrawRoute(mustPrefix(t, "1.1.1.1/32"), "peer"); !errors.Is(err, grllgr.ErrSessionNotConnected) {
		t.Fatalf("Withdraw before up error = %v", err)
	}
	if _, err := manager.EndOfRIB("peer"); !errors.Is(err, grllgr.ErrSessionNotConnected) {
		t.Fatalf("EOR before up error = %v", err)
	}

	if _, err := manager.SessionUp("peer"); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.UpsertRoute(testPath("peer", "1.1.1.1/32", 100)); err != nil {
		t.Fatal(err)
	}
	invalid := grllgr.Path{PeerID: "peer"}
	if _, err := manager.UpsertRoute(invalid); !errors.Is(err, grllgr.ErrInvalidPrefix) {
		t.Fatalf("invalid prefix error = %v, want ErrInvalidPrefix", err)
	}

	if err := manager.RemovePeer("peer"); err != nil {
		t.Fatal(err)
	}
	if _, ok := manager.PeerStatus("peer"); ok {
		t.Fatal("PeerStatus must be absent after RemovePeer")
	}
	if manager.RIB().Len() != 0 {
		t.Fatalf("RemovePeer must delete routes, RIB Len=%d", manager.RIB().Len())
	}
	if err := manager.RemovePeer("peer"); !errors.Is(err, grllgr.ErrUnknownPeer) {
		t.Fatalf("second RemovePeer error = %v, want ErrUnknownPeer", err)
	}
}

func TestCommunityAndFamilyStrings(t *testing.T) {
	if grllgr.CommunityLLGRStale.String() != "65535:6" {
		t.Fatalf("LLGR_STALE string = %q", grllgr.CommunityLLGRStale.String())
	}
	if grllgr.CommunityNoLLGR.String() != "65535:7" {
		t.Fatalf("NO_LLGR string = %q", grllgr.CommunityNoLLGR.String())
	}
	if got := grllgr.Community(0xFDE90064).String(); got != "65001:100" {
		t.Fatalf("private community string = %q, want 65001:100", got)
	}
	if got := grllgr.IPv4Unicast().String(); got != "ipv4-unicast" {
		t.Fatalf("IPv4 family string = %q", got)
	}
	if got := grllgr.IPv6Unicast().String(); got != "ipv6-unicast" {
		t.Fatalf("IPv6 family string = %q", got)
	}
}
