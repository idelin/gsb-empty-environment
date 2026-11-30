package bgp

import (
	"errors"
	"net/netip"
	"reflect"
	"testing"
)

func ribAttributes(t *testing.T, localPref uint32, asns ...uint32) []PathAttribute {
	t.Helper()
	encodedPath, err := EncodeASPath(ASPath{seq(asns...)}, false)
	if err != nil {
		t.Fatal(err)
	}
	return []PathAttribute{
		pathAttribute(AttrTransitive, AttrOrigin, []byte{0}),
		pathAttribute(AttrTransitive, AttrASPath, encodedPath),
		pathAttribute(AttrTransitive, AttrNextHop, []byte{192, 0, 2, 1}),
		pathAttribute(AttrTransitive, AttrLocalPref, []byte{
			byte(localPref >> 24), byte(localPref >> 16), byte(localPref >> 8), byte(localPref),
		}),
	}
}

func TestAdjRIBInKeepsPathIDsIndependent(t *testing.T) {
	prefix := netip.MustParsePrefix("10.0.0.0/8")
	peer := PeerInfo{
		Address: netip.MustParseAddr("192.0.2.1"),
		AS:      65001,
		LocalAS: 65000,
		EBGP:    true,
	}
	rib := NewAdjRIBIn()

	addThree := &Update{
		PathAttributes: ribAttributes(t, 100, 65001, 65002),
		NLRI: []NLRI{
			{Prefix: prefix, PathID: 10},
			{Prefix: prefix, PathID: 20},
			{Prefix: prefix, PathID: 30},
		},
	}
	change, err := rib.ApplyUpdate(addThree, peer)
	if err != nil {
		t.Fatalf("ApplyUpdate add: %v", err)
	}
	if change != (RIBChange{Added: 3}) {
		t.Fatalf("add change = %+v, want Added=3", change)
	}
	if rib.Len() != 3 {
		t.Fatalf("Len = %d, want 3", rib.Len())
	}

	replaceTen := &Update{
		PathAttributes: ribAttributes(t, 200, 65001, 65003),
		NLRI:           []NLRI{{Prefix: prefix, PathID: 10}},
	}
	change, err = rib.ApplyUpdate(replaceTen, peer)
	if err != nil {
		t.Fatalf("ApplyUpdate replace: %v", err)
	}
	if change != (RIBChange{Replaced: 1}) {
		t.Fatalf("replace change = %+v, want Replaced=1", change)
	}
	if got, ok := rib.Get(prefix, 10); !ok || got.LocalPref != 200 {
		t.Fatalf("PathID 10 was not replaced: %#v, %v", got, ok)
	}
	if _, ok := rib.Get(prefix, 20); !ok {
		t.Fatal("replacing PathID 10 removed PathID 20")
	}
	if _, ok := rib.Get(prefix, 30); !ok {
		t.Fatal("replacing PathID 10 removed PathID 30")
	}

	withdrawTwenty := &Update{WithdrawnRoutes: []NLRI{{Prefix: prefix, PathID: 20}}}
	change, err = rib.ApplyUpdate(withdrawTwenty, peer)
	if err != nil {
		t.Fatalf("ApplyUpdate withdraw: %v", err)
	}
	if change != (RIBChange{Withdrawn: 1}) {
		t.Fatalf("withdraw change = %+v, want Withdrawn=1", change)
	}
	if got := pathIDs(rib.ForPrefix(prefix)); !reflect.DeepEqual(got, []uint32{10, 30}) {
		t.Fatalf("PathIDs after withdraw = %v, want [10 30]", got)
	}

	addForty := &Update{
		PathAttributes: ribAttributes(t, 100, 65001, 65004),
		NLRI:           []NLRI{{Prefix: prefix, PathID: 40}},
	}
	change, err = rib.ApplyUpdate(addForty, peer)
	if err != nil {
		t.Fatalf("ApplyUpdate add another PathID: %v", err)
	}
	if change != (RIBChange{Added: 1}) {
		t.Fatalf("add change = %+v, want Added=1", change)
	}
	if got := pathIDs(rib.ForPrefix(prefix)); !reflect.DeepEqual(got, []uint32{10, 30, 40}) {
		t.Fatalf("PathIDs after add = %v, want [10 30 40]", got)
	}

	withdrawMissing := &Update{WithdrawnRoutes: []NLRI{{Prefix: prefix, PathID: 99}}}
	change, err = rib.ApplyUpdate(withdrawMissing, peer)
	if err != nil {
		t.Fatalf("ApplyUpdate missing withdraw: %v", err)
	}
	if change != (RIBChange{}) {
		t.Fatalf("missing withdraw change = %+v, want zero", change)
	}
}

func TestAdjRIBInAddPathCodecIntegration(t *testing.T) {
	prefix := netip.MustParsePrefix("203.0.113.0/24")
	peer := PeerInfo{Address: netip.MustParseAddr("192.0.2.2"), AS: 65001, LocalAS: 65000, EBGP: true}
	update := &Update{
		PathAttributes: ribAttributes(t, 100, 65001, 65002),
		NLRI: []NLRI{
			{Prefix: prefix, PathID: 100},
			{Prefix: prefix, PathID: 200},
		},
	}
	opts := AddPathBoth(true)
	wire, err := update.MarshalBinaryWithOptions(opts)
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := DecodeUpdate(wire, opts)
	if err != nil {
		t.Fatal(err)
	}
	rib := NewAdjRIBIn()
	if _, err := rib.ApplyUpdate(decoded, peer); err != nil {
		t.Fatal(err)
	}
	if got := pathIDs(rib.ForPrefix(prefix)); !reflect.DeepEqual(got, []uint32{100, 200}) {
		t.Fatalf("PathIDs = %v, want [100 200]", got)
	}

	withdraw := &Update{WithdrawnRoutes: []NLRI{{Prefix: prefix, PathID: 100}}}
	wire, err = withdraw.MarshalBinaryWithOptions(opts)
	if err != nil {
		t.Fatal(err)
	}
	decoded, err = DecodeUpdate(wire, opts)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := rib.ApplyUpdate(decoded, peer); err != nil {
		t.Fatal(err)
	}
	if got := pathIDs(rib.ForPrefix(prefix)); !reflect.DeepEqual(got, []uint32{200}) {
		t.Fatalf("PathIDs after withdraw = %v, want [200]", got)
	}
}

func TestAdjRIBInUpdateIsAtomicOnASLoop(t *testing.T) {
	prefix := netip.MustParsePrefix("10.0.0.0/8")
	peer := PeerInfo{Address: netip.MustParseAddr("192.0.2.1"), AS: 65001, LocalAS: 65000, EBGP: true}
	rib := NewAdjRIBIn()
	good := &Update{
		PathAttributes: ribAttributes(t, 100, 65001, 65002),
		NLRI:           []NLRI{{Prefix: prefix, PathID: 1}},
	}
	if _, err := rib.ApplyUpdate(good, peer); err != nil {
		t.Fatal(err)
	}

	looped := &Update{
		PathAttributes: ribAttributes(t, 300, 65001, 65000),
		NLRI:           []NLRI{{Prefix: prefix, PathID: 2}},
	}
	if _, err := rib.ApplyUpdate(looped, peer); !errors.Is(err, ErrASLoop) {
		t.Fatalf("ApplyUpdate error = %v, want ErrASLoop", err)
	}
	if rib.Len() != 1 {
		t.Fatalf("Len after looped update = %d, want 1", rib.Len())
	}
	if got, ok := rib.Get(prefix, 1); !ok || got.LocalPref != 100 {
		t.Fatalf("existing path changed after failed update: %#v, %v", got, ok)
	}
	if _, ok := rib.Get(prefix, 2); ok {
		t.Fatal("looped path was installed")
	}
}

func TestAdjRIBInWithoutAddPathReplacesPathIDZero(t *testing.T) {
	prefix := netip.MustParsePrefix("198.51.100.0/24")
	peer := PeerInfo{Address: netip.MustParseAddr("192.0.2.1"), AS: 65001, LocalAS: 65000, EBGP: true}
	rib := NewAdjRIBIn()
	first := &Update{
		PathAttributes: ribAttributes(t, 100, 65001),
		NLRI:           []NLRI{{Prefix: prefix}},
	}
	if change, err := rib.ApplyUpdate(first, peer); err != nil || change != (RIBChange{Added: 1}) {
		t.Fatalf("first apply change=%+v err=%v", change, err)
	}
	second := &Update{
		PathAttributes: ribAttributes(t, 150, 65001),
		NLRI:           []NLRI{{Prefix: prefix}},
	}
	if change, err := rib.ApplyUpdate(second, peer); err != nil || change != (RIBChange{Replaced: 1}) {
		t.Fatalf("second apply change=%+v err=%v", change, err)
	}
	if rib.Len() != 1 {
		t.Fatalf("Len = %d, want 1", rib.Len())
	}
	if got, _ := rib.Get(prefix, 0); got.LocalPref != 150 {
		t.Fatalf("LocalPref = %d, want 150", got.LocalPref)
	}
}

func TestAdjRIBInBestUsesAllPathIDs(t *testing.T) {
	prefix := netip.MustParsePrefix("203.0.113.0/24")
	peer := PeerInfo{
		Address:   netip.MustParseAddr("192.0.2.1"),
		AS:        65001,
		LocalAS:   65000,
		EBGP:      true,
		RouterID:  netip.MustParseAddr("198.51.100.1"),
		IGPMetric: 10,
	}
	rib := NewAdjRIBIn()
	update := &Update{
		PathAttributes: ribAttributes(t, 100, 65001, 65002),
		NLRI:           []NLRI{{Prefix: prefix, PathID: 1}},
	}
	if _, err := rib.ApplyUpdate(update, peer); err != nil {
		t.Fatal(err)
	}
	update = &Update{
		PathAttributes: ribAttributes(t, 300, 65001, 65003),
		NLRI:           []NLRI{{Prefix: prefix, PathID: 2}},
	}
	if _, err := rib.ApplyUpdate(update, peer); err != nil {
		t.Fatal(err)
	}
	best, err := rib.Best(prefix, BestPathOptions{})
	if err != nil {
		t.Fatalf("Best: %v", err)
	}
	if best.PathID != 2 {
		t.Fatalf("best PathID = %d, want 2", best.PathID)
	}
	if !rib.Withdraw(prefix, 2) {
		t.Fatal("withdraw PathID 2 failed")
	}
	best, err = rib.Best(prefix, BestPathOptions{})
	if err != nil {
		t.Fatalf("Best after withdraw: %v", err)
	}
	if best.PathID != 1 {
		t.Fatalf("best PathID after withdraw = %d, want 1", best.PathID)
	}
}

func pathIDs(paths []*Path) []uint32 {
	out := make([]uint32, len(paths))
	for i, path := range paths {
		out[i] = path.PathID
	}
	return out
}
