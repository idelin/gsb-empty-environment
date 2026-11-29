package bmp

import "testing"

func TestDiffPrePostRejectedAndModified(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}

	nh := AttrNextHopValue(v4Prefix("10.0.0.1", 32).IP)
	rejected := v4Prefix("10.1.0.0", 24)
	modified := v4Prefix("10.2.0.0", 24)
	accepted := v4Prefix("10.3.0.0", 24)

	preHeader := ph
	postHeader := ph
	postHeader.Flags = PeerFlags(FlagL)

	preAttrs := []BGPAttribute{
		AttrOriginValue(0), nh,
		AttrLocalPrefValue(100), AttrMEDValue(50),
		AttrCommunitiesValue(0x00010001),
	}
	// Pre-policy learns all three prefixes.
	for _, p := range []Prefix{rejected, modified, accepted} {
		if err := mon.HandleMessage(routeMessage(preHeader, ipv4Update([]Prefix{p}, nil, preAttrs...))); err != nil {
			t.Fatal(err)
		}
	}

	// Post-policy: rejected disappears; modified has changed policy attributes.
	postModifiedAttrs := []BGPAttribute{
		AttrOriginValue(0), nh,
		AttrLocalPrefValue(200), AttrMEDValue(75),
		AttrCommunitiesValue(0x00010001, 0x00020002),
	}
	if err := mon.HandleMessage(routeMessage(postHeader, ipv4Update([]Prefix{modified}, nil, postModifiedAttrs...))); err != nil {
		t.Fatal(err)
	}
	if err := mon.HandleMessage(routeMessage(postHeader, ipv4Update([]Prefix{accepted}, nil, preAttrs...))); err != nil {
		t.Fatal(err)
	}

	diffs, err := mon.DiffPrePost(ph.Key())
	if err != nil {
		t.Fatal(err)
	}
	var rejects, modifiedDiffs int
	for _, diff := range diffs {
		switch diff.Kind {
		case DiffRejected:
			rejects++
			if diff.Prefix.IP.String() != rejected.IP.String() {
				t.Fatalf("wrong rejected prefix: %s", diff.Prefix.IP)
			}
		case DiffModified:
			modifiedDiffs++
			if !diff.LocalPrefChanged || *diff.LocalPref.Before != 100 || *diff.LocalPref.After != 200 {
				t.Fatalf("localpref diff wrong: %+v", diff.LocalPref)
			}
			if !diff.MEDChanged || *diff.MED.Before != 50 || *diff.MED.After != 75 {
				t.Fatalf("med diff wrong: %+v", diff.MED)
			}
			if !diff.CommunitiesChanged || len(diff.PostCommunities) != 2 {
				t.Fatalf("community diff wrong: %+v", diff)
			}
		case DiffOnlyPostPolicy:
			t.Fatal("unexpected post-only prefix")
		}
	}
	if rejects != 1 || modifiedDiffs != 1 {
		t.Fatalf("rejects=%d modified=%d, diffs=%+v", rejects, modifiedDiffs, diffs)
	}
}

func TestDiffNoDifferenceWhenIdentical(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}
	attrs := []BGPAttribute{
		AttrOriginValue(0),
		AttrNextHopValue(v4Prefix("10.0.0.1", 32).IP),
		AttrLocalPrefValue(100),
	}
	prefix := v4Prefix("10.9.0.0", 24)
	post := ph
	post.Flags = PeerFlags(FlagL)
	if err := mon.HandleMessage(routeMessage(ph, ipv4Update([]Prefix{prefix}, nil, attrs...))); err != nil {
		t.Fatal(err)
	}
	if err := mon.HandleMessage(routeMessage(post, ipv4Update([]Prefix{prefix}, nil, attrs...))); err != nil {
		t.Fatal(err)
	}
	diffs, err := mon.DiffPrePost(ph.Key())
	if err != nil {
		t.Fatal(err)
	}
	if len(diffs) != 0 {
		t.Fatalf("expected no differences, got %+v", diffs)
	}
}

func TestDiffUnknownPeer(t *testing.T) {
	mon := NewMonitor()
	key := testPeerHeader(PeerTypeGlobalInstance, 0, 1, "192.0.2.1").Key()
	if _, err := mon.DiffPrePost(key); err != ErrUnknownPeer {
		t.Fatalf("err = %v", err)
	}
}
