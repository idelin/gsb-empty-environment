package peering

import "testing"

func ev(epoch, version uint32) EVersion { return EVersion{Epoch: epoch, Version: version} }

func osdMap(epoch uint32, acting []int, up ...int) OSDMap {
	m := OSDMap{Epoch: epoch, Acting: acting, Up: map[int]bool{}, Size: 3, MinSize: 2}
	for _, o := range up {
		m.Up[o] = true
	}
	return m
}

// A maybe_went_rw interval whose surviving members are all unreachable
// must pin the PG in Down; once enough members report in, peering
// completes and the PG activates.
func TestMaybeWentRWIntervalAllLostForcesDown(t *testing.T) {
	info := Info{
		LastUpdate:       ev(5, 10),
		LastComplete:     ev(5, 10),
		LogTail:          ev(5, 1),
		LastEpochStarted: 10,
		LastEpochClean:   10,
	}
	pg := NewPG(0, 3, 2, osdMap(11, []int{0, 1, 2}, 0, 1, 2), info)
	// Epoch 12: osd.1 and osd.2 are unreachable but NOT confirmed down
	// (network partition), so the map still shows them up.
	if !pg.Reset(osdMap(12, []int{0, 1, 2}, 0, 1, 2)) {
		t.Fatal("Reset rejected a newer epoch")
	}
	intervals := pg.PastIntervals()
	if len(intervals) != 1 || !intervals[0].MaybeWentRW {
		t.Fatalf("expected one maybe_went_rw interval, got %+v", intervals)
	}
	if pg.Active() {
		t.Fatal("PG went ACTIVE with a maybe_went_rw interval fully unreachable")
	}
	if !pg.Down() {
		t.Fatalf("PG must stay DOWN, got %v", pg.State())
	}
	if pg.CanWrite() {
		t.Fatal("writes must be blocked while DOWN")
	}

	// osd.1 reports in: 2 of 3 members contacted >= len(acting)-min_size+1.
	pg.GetInfo(1, info)
	if !pg.Active() {
		t.Fatalf("PG should activate once the interval is covered, state %v", pg.State())
	}
	if !pg.CanWrite() {
		t.Fatal("writes should be admitted after activation")
	}
	if !pg.Undersized() {
		t.Fatal("acting set of 2 with size 3 must be undersized")
	}
}

// Divergent entries (same version, older epoch = uncommitted write) must
// be trimmed exactly, and the committed authoritative entries must be
// replayed through the Missing set.
func TestDivergentLogPreciseTrim(t *testing.T) {
	authLog := PGLog{
		Head: ev(6, 4),
		Tail: ev(5, 1),
		Log: []LogEntry{
			{Version: ev(5, 1), Object: "objA", Op: "write"},
			{Version: ev(5, 2), Object: "objB", Op: "write"},
			{Version: ev(6, 3), Object: "objC", Op: "write"},
			{Version: ev(6, 4), Object: "objB", Op: "write"},
		},
	}
	authInfo := Info{LastUpdate: ev(6, 4), LogTail: ev(5, 1)}
	peerLog := PGLog{
		Head: ev(5, 3),
		Tail: ev(5, 1),
		Log: []LogEntry{
			{Version: ev(5, 1), Object: "objA", Op: "write"},
			{Version: ev(5, 2), Object: "objB", Op: "write"},
			{Version: ev(5, 3), Object: "objX", Op: "write"}, // divergent: never committed
		},
	}
	peerInfo := Info{LastUpdate: ev(5, 3), LogTail: ev(5, 1)}

	divergent, missing := MergeLog(authInfo, authLog, peerInfo, peerLog)
	if len(divergent) != 1 || divergent[0].Version != ev(5, 3) || divergent[0].Object != "objX" {
		t.Fatalf("expected exactly one divergent entry 5'3/objX, got %+v", divergent)
	}
	if len(missing) != 2 || missing[0].Version != ev(6, 3) || missing[1].Version != ev(6, 4) {
		t.Fatalf("expected missing 6'3 and 6'4, got %+v", missing)
	}

	m := BuildMissing(missing, peerLog, authLog)
	if item := m.Items["objC"]; item.Need != ev(6, 3) || !item.Have.IsZero() {
		t.Fatalf("objC: need 6'3 have 0'0, got %+v", item)
	}
	if item := m.Items["objB"]; item.Need != ev(6, 4) || item.Have != ev(5, 2) {
		t.Fatalf("objB: need 6'4 have 5'2, got %+v", item)
	}
}

// With fewer than min_size recoverable members the PG must stay Inactive
// and refuse writes, without being Down.
func TestMinorityBelowMinSizeRefusesWrites(t *testing.T) {
	info := Info{
		LastUpdate:       ev(6, 20),
		LastComplete:     ev(6, 20),
		LogTail:          ev(6, 1),
		LastEpochStarted: 11,
		LastEpochClean:   11,
	}
	log := PGLog{Head: ev(6, 20), Tail: ev(6, 1)}
	pg := NewPG(0, 3, 2, osdMap(11, []int{0, 1, 2}, 0, 1, 2), info)
	pg.Reset(osdMap(12, []int{0, 1, 2}, 0))
	// osd.1 and osd.2 are confirmed down, so past intervals are covered
	// by osd.0 alone; the PG must not go Down, only Inactive.
	pg.MarkOSDDown(1)
	pg.MarkOSDDown(2)
	pg.GetLog(0, log)

	if pg.Active() {
		t.Fatal("PG must not activate with 1 of 3 replicas and min_size 2")
	}
	if pg.Down() {
		t.Fatal("confirmed-down members must not force the PG Down")
	}
	if pg.State() != StateInactive {
		t.Fatalf("expected Inactive, got %v", pg.State())
	}
	if pg.CanWrite() {
		t.Fatal("minority PG must refuse writes")
	}

	// osd.1 rejoins with an identical log: the PG activates.
	pg.Reset(osdMap(13, []int{0, 1, 2}, 0, 1))
	pg.GetLog(0, log)
	pg.GetInfo(1, info)
	pg.GetLog(1, log)
	if !pg.Active() || !pg.CanWrite() {
		t.Fatalf("PG should activate with 2 recoverable members, state %v", pg.State())
	}
	if !pg.Undersized() {
		t.Fatal("2 of 3 acting members must be undersized")
	}
}

// A stale primary rejoining after missing committed writes must be handed
// the exact Missing set, and a replica carrying divergent entries must be
// handed the exact rollback list.
func TestRejoiningPrimaryMissingSetAndRollback(t *testing.T) {
	selfInfo := Info{
		LastUpdate:       ev(7, 6),
		LastComplete:     ev(7, 6),
		LogTail:          ev(6, 4),
		LastEpochStarted: 8,
		LastEpochClean:   6,
	}
	authLog := PGLog{
		Head: ev(7, 6),
		Tail: ev(6, 4),
		Log: []LogEntry{
			{Version: ev(7, 5), Object: "objD", Op: "write"},
			{Version: ev(7, 6), Object: "objE", Op: "write"},
		},
	}
	// osd.0 is the old primary: it missed everything after 6'4.
	staleInfo := Info{LastUpdate: ev(6, 4), LastComplete: ev(6, 4), LogTail: ev(6, 1), LastEpochClean: 6}
	staleLog := PGLog{
		Head: ev(6, 4),
		Tail: ev(6, 1),
		Log:  []LogEntry{{Version: ev(6, 4), Object: "objC", Op: "write"}},
	}
	// osd.3 carries a divergent uncommitted write 6'5.
	divergentInfo := Info{LastUpdate: ev(6, 5), LastComplete: ev(6, 4), LogTail: ev(6, 4), LastEpochClean: 6}
	divergentLog := PGLog{
		Head: ev(6, 5),
		Tail: ev(6, 4),
		Log: []LogEntry{
			{Version: ev(7, 5), Object: "objD", Op: "write"},
			{Version: ev(6, 5), Object: "objZ", Op: "write"},
		},
	}

	pg := NewPG(1, 3, 2, osdMap(7, []int{1, 2, 3}, 1, 2, 3), selfInfo)
	pg.Reset(osdMap(8, []int{0, 1, 2}, 0, 1, 2))
	pg.GetLog(1, authLog)
	pg.GetInfo(0, staleInfo)
	pg.GetLog(0, staleLog)
	pg.GetInfo(2, selfInfo)
	pg.GetLog(2, authLog)
	pg.GetInfo(3, divergentInfo)
	pg.GetLog(3, divergentLog)

	if !pg.Active() {
		t.Fatalf("PG should activate, state %v", pg.State())
	}
	if pg.AuthShard() != 1 {
		t.Fatalf("auth shard should be osd.1, got %d", pg.AuthShard())
	}

	m := pg.Missing(0)
	if len(m.Items) != 2 || m.Items["objD"].Need != ev(7, 5) || m.Items["objE"].Need != ev(7, 6) {
		t.Fatalf("stale primary missing set wrong: %+v", m.Items)
	}
	if pg.UpToDate(0) {
		t.Fatal("stale primary must not be up-to-date")
	}
	if !pg.Degraded() {
		t.Fatal("PG with a lagging replica must be degraded")
	}

	rb := pg.Rollback(3)
	if len(rb) != 1 || rb[0].Version != ev(6, 5) || rb[0].Object != "objZ" {
		t.Fatalf("osd.3 must roll back exactly 6'5/objZ, got %+v", rb)
	}
	if !pg.CanWrite() {
		t.Fatal("PG with 4 recoverable members must admit writes")
	}
}

// Incomplete replicas are excluded from authoritative log election even
// when they claim the newest last_update.
func TestFindBestInfoSkipsIncomplete(t *testing.T) {
	infos := map[int]Info{
		0: {LastUpdate: ev(9, 9), Incomplete: true},
		1: {LastUpdate: ev(8, 5)},
		2: {LastUpdate: ev(8, 7)},
	}
	auth, best, ok := FindBestInfo(infos)
	if !ok || auth != 2 || best.LastUpdate != ev(8, 7) {
		t.Fatalf("expected osd.2 authoritative, got auth=%d info=%+v", auth, best)
	}

	allBad := map[int]Info{0: {Incomplete: true}, 1: {Incomplete: true}}
	if _, _, ok := FindBestInfo(allBad); ok {
		t.Fatal("all-incomplete candidates must fail election")
	}
}

// last_epoch_started only moves forward, and stale OSDMap epochs are
// rejected by Reset.
func TestLastEpochStartedMonotonic(t *testing.T) {
	info := Info{
		LastUpdate:       ev(9, 3),
		LastComplete:     ev(9, 3),
		LogTail:          ev(9, 1),
		LastEpochStarted: 20,
		LastEpochClean:   20,
	}
	pg := NewPG(0, 3, 1, osdMap(21, []int{0, 1, 2}, 0), info)
	pg.MarkOSDDown(1)
	pg.MarkOSDDown(2)
	if !pg.Active() {
		t.Fatal("PG with min_size 1 should activate alone")
	}
	if pg.LastEpochStarted() != 21 {
		t.Fatalf("last_epoch_started should advance to 21, got %d", pg.LastEpochStarted())
	}
	if pg.Reset(osdMap(19, []int{0, 1, 2}, 0)) {
		t.Fatal("Reset must reject a regressive epoch")
	}
	if pg.Epoch != 21 {
		t.Fatalf("epoch must stay 21, got %d", pg.Epoch)
	}
	if !pg.Active() || pg.LastEpochStarted() != 21 {
		t.Fatalf("last_epoch_started must never regress, got %d", pg.LastEpochStarted())
	}
}
