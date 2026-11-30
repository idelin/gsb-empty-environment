package pgmvcc

import "testing"

func vacuumHeader(xmin, xmax TransactionId, mask InfoMask) HeapTupleHeader {
	return HeapTupleHeader{Xmin: xmin, Xmax: xmax, Infomask: mask}
}

func TestHeapTupleSatisfiesVacuumClassification(t *testing.T) {
	clog := CLOGMap{
		10: COMMITTED,
		11: ABORTED,
		12: IN_PROGRESS,
		20: COMMITTED,
		21: ABORTED,
		22: IN_PROGRESS,
		25: COMMITTED,
		30: COMMITTED,
	}
	store := MultiXactMap{
		1: {
			{Xid: 30, Status: MultiXactStatusShare},
			{Xid: 20, Status: MultiXactStatusForUpdate},
		},
		2: {
			{Xid: 30, Status: MultiXactStatusShare},
			{Xid: 31, Status: MultiXactStatusKeyShare},
		},
		3: {
			{Xid: 30, Status: MultiXactStatusShare},
			{Xid: 12, Status: MultiXactStatusNoKeyUpdate},
		},
	}

	tests := []struct {
		name   string
		header HeapTupleHeader
		want   TupleStatus
	}{
		{"live", vacuumHeader(10, 0, 0), LIVE},
		{"aborted insert", vacuumHeader(11, 0, 0), DEAD},
		{"insert in progress", vacuumHeader(12, 0, 0), INSERT_IN_PROGRESS},
		{"deleted before horizon", vacuumHeader(10, 20, 0), DEAD},
		{"deleted at horizon", vacuumHeader(10, 25, 0), RECENTLY_DEAD},
		{"delete in progress", vacuumHeader(10, 22, 0), DELETE_IN_PROGRESS},
		{"aborted delete", vacuumHeader(10, 21, 0), LIVE},
		{"lock-only delete", vacuumHeader(10, 20, XMAX_IS_LOCK_ONLY), LIVE},
		{"multi update before horizon", multiXactHeader(10, 1), DEAD},
		{"multi locks only", multiXactHeader(10, 2), LIVE},
		{"multi update in progress", multiXactHeader(10, 3), DELETE_IN_PROGRESS},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			got := HeapTupleSatisfiesVacuum(&test.header, 25, clog, store)
			if got != test.want {
				t.Fatalf("status = %v, want %v", got, test.want)
			}
		})
	}

	recent := multiXactHeader(10, 4)
	store[4] = []MultiXactMember{{Xid: 30, Status: MultiXactStatusForUpdate}}
	if got := HeapTupleSatisfiesVacuum(&recent, 25, clog, store); got != RECENTLY_DEAD {
		t.Fatalf("recent multi update status = %v, want RECENTLY_DEAD", got)
	}
}

func TestVacuumRemovesDeadAndCleansLocks(t *testing.T) {
	clog := CLOGMap{
		10: COMMITTED,
		11: ABORTED,
		12: IN_PROGRESS,
		20: COMMITTED,
		21: ABORTED,
		22: IN_PROGRESS,
		30: COMMITTED,
	}
	relation := &HeapRelation{
		RelFrozenXid: 5,
		Tuples: []HeapTuple{
			NewHeapTuple(vacuumHeader(11, 0, 0), []byte("aborted")),
			NewHeapTuple(vacuumHeader(10, 20, 0), []byte("deleted")),
			NewHeapTuple(vacuumHeader(10, 0, 0), []byte("live")),
			NewHeapTuple(vacuumHeader(10, 30, 0), []byte("recent")),
			NewHeapTuple(vacuumHeader(12, 0, 0), []byte("inserting")),
			NewHeapTuple(vacuumHeader(10, 21, XMAX_IS_LOCK_ONLY), []byte("aborted-lock")),
			NewHeapTuple(vacuumHeader(10, 20, XMAX_IS_LOCK_ONLY), []byte("old-lock")),
			NewHeapTuple(vacuumHeader(10, 22, XMAX_IS_LOCK_ONLY), []byte("active-lock")),
		},
	}

	result := Vacuum(relation, VacuumOptions{OldestXmin: 25}, clog, nil)

	if result.Removed != 2 || len(relation.Tuples) != 6 {
		t.Fatalf("removed=%d kept=%d, want 2 and 6", result.Removed, len(relation.Tuples))
	}
	if result.Frozen != 0 {
		t.Fatalf("ordinary VACUUM froze %d tuples", result.Frozen)
	}
	if result.Rewritten != 2 {
		t.Fatalf("rewritten=%d, want 2 lock cleanups", result.Rewritten)
	}
	wantStatuses := []TupleStatus{
		DEAD, DEAD, LIVE, RECENTLY_DEAD, INSERT_IN_PROGRESS, LIVE, LIVE, LIVE,
	}
	for index, want := range wantStatuses {
		if result.Statuses[index] != want {
			t.Fatalf("status[%d] = %v, want %v", index, result.Statuses[index], want)
		}
	}

	byName := make(map[string]HeapTuple, len(relation.Tuples))
	for _, tuple := range relation.Tuples {
		byName[string(tuple.Data)] = tuple
	}
	for _, name := range []string{"aborted-lock", "old-lock"} {
		if tuple := byName[name]; tuple.Header.Xmax != InvalidTransactionId ||
			tuple.Header.Infomask.Has(XMAX_IS_LOCK_ONLY) {
			t.Fatalf("%s xmax was not cleared: %+v", name, tuple.Header)
		}
	}
	if tuple := byName["active-lock"]; tuple.Header.Xmax != 22 ||
		!tuple.Header.Infomask.Has(XMAX_IS_LOCK_ONLY) {
		t.Fatalf("active lock must be preserved: %+v", tuple.Header)
	}
	if result.NewRelFrozenXid != 10 {
		t.Fatalf("relfrozenxid = %v, want 10", result.NewRelFrozenXid)
	}
}

func TestVacuumFreezeAdvancesFrozenXidSafely(t *testing.T) {
	clog := CLOGMap{}
	for _, xid := range []TransactionId{200, 260, 275, 320} {
		clog.Commit(xid)
	}
	clog.SetStatus(280, IN_PROGRESS)

	relation := &HeapRelation{
		RelFrozenXid: 100,
		Tuples: []HeapTuple{
			NewHeapTuple(vacuumHeader(200, 0, 0), nil),
			NewHeapTuple(vacuumHeader(260, 0, 0), nil),
			NewHeapTuple(vacuumHeader(275, 0, 0), nil),
			NewHeapTuple(vacuumHeader(280, 0, 0), nil),
			NewHeapTuple(vacuumHeader(320, 0, 0), nil),
		},
	}

	result := VacuumFreeze(relation, VacuumOptions{
		OldestXmin:  400,
		FreezeLimit: 300,
	}, clog, nil)

	if result.Frozen != 3 {
		t.Fatalf("frozen=%d, want 3", result.Frozen)
	}
	for _, index := range []int{0, 1, 2} {
		if !relation.Tuples[index].Header.IsXminFrozen() {
			t.Fatalf("tuple %d was not frozen", index)
		}
	}
	for _, index := range []int{3, 4} {
		if relation.Tuples[index].Header.IsXminFrozen() {
			t.Fatalf("tuple %d must not be frozen", index)
		}
	}
	if result.NewRelFrozenXid != 280 {
		t.Fatalf("relfrozenxid = %v, want active xid 280", result.NewRelFrozenXid)
	}
	for _, tuple := range relation.Tuples {
		if tuple.Header.IsXminFrozen() {
			continue
		}
		if XidPrecedes(tuple.Header.Xmin, result.NewRelFrozenXid) {
			t.Fatalf("relfrozenxid %v passed unfrozen xmin %v",
				result.NewRelFrozenXid, tuple.Header.Xmin)
		}
	}
}

func TestVacuumWatermarkRespectsActiveXids(t *testing.T) {
	clog := CLOGMap{250: COMMITTED}
	relation := &HeapRelation{
		RelFrozenXid: 100,
		Tuples: []HeapTuple{
			NewHeapTuple(vacuumHeader(250, 0, 0), nil),
		},
	}

	result := VacuumFreeze(relation, VacuumOptions{
		OldestXmin:  400,
		FreezeLimit: 300,
		ActiveXids:  []TransactionId{220},
	}, clog, nil)

	if !relation.Tuples[0].Header.IsXminFrozen() {
		t.Fatal("xmin 250 should have been frozen")
	}
	if result.NewRelFrozenXid != 220 {
		t.Fatalf("relfrozenxid = %v, want active xid 220", result.NewRelFrozenXid)
	}
}

func TestVacuumOrdinaryDoesNotFreeze(t *testing.T) {
	clog := CLOGMap{200: COMMITTED}
	relation := &HeapRelation{
		RelFrozenXid: 100,
		Tuples:       []HeapTuple{NewHeapTuple(vacuumHeader(200, 0, 0), nil)},
	}

	result := Vacuum(relation, VacuumOptions{
		OldestXmin:  350,
		FreezeLimit: 250,
	}, clog, nil)

	if result.Frozen != 0 || relation.Tuples[0].Header.IsXminFrozen() {
		t.Fatal("ordinary VACUUM must not set frozen hint bits")
	}
	if result.NewRelFrozenXid != 200 {
		t.Fatalf("relfrozenxid = %v, want oldest surviving xmin 200", result.NewRelFrozenXid)
	}
}

func TestVacuumMultiXactCleanup(t *testing.T) {
	clog := CLOGMap{
		10: COMMITTED,
		20: COMMITTED,
		21: ABORTED,
		22: IN_PROGRESS,
		30: COMMITTED,
	}

	t.Run("old lock members are dropped and list collapses", func(t *testing.T) {
		store := NewMultiXactHeap()
		store.AddMultiXact(7, []MultiXactMember{
			{Xid: 20, Status: MultiXactStatusShare},
			{Xid: 30, Status: MultiXactStatusForUpdate},
		})
		relation := &HeapRelation{
			RelFrozenXid: 5,
			Tuples:       []HeapTuple{NewHeapTuple(multiXactHeader(10, 7), nil)},
		}
		snapshot := NewSnapshot(3, 100, nil, 0)
		before := HeapTupleSatisfiesMVCC(&relation.Tuples[0].Header, snapshot, clog, store, nil)

		result := Vacuum(relation, VacuumOptions{OldestXmin: 25}, clog, store)
		header := relation.Tuples[0].Header
		if header.Infomask.Has(XMAX_IS_MULTI) {
			t.Fatal("single remaining updater should collapse to a plain xmax")
		}
		if header.Xmax != 30 || result.Rewritten != 1 {
			t.Fatalf("xmax=%v rewritten=%d, want 30 and 1", header.Xmax, result.Rewritten)
		}
		after := HeapTupleSatisfiesMVCC(&relation.Tuples[0].Header, snapshot, clog, store, nil)
		if before != after {
			t.Fatalf("visibility changed from %v to %v", before, after)
		}
	})

	t.Run("partially stale list is reallocated", func(t *testing.T) {
		store := NewMultiXactHeap()
		store.AddMultiXact(7, []MultiXactMember{
			{Xid: 20, Status: MultiXactStatusShare},
			{Xid: 22, Status: MultiXactStatusKeyShare},
			{Xid: 30, Status: MultiXactStatusNoKeyUpdate},
		})
		relation := &HeapRelation{
			RelFrozenXid: 5,
			Tuples:       []HeapTuple{NewHeapTuple(multiXactHeader(10, 7), nil)},
		}

		result := Vacuum(relation, VacuumOptions{OldestXmin: 25}, clog, store)
		header := relation.Tuples[0].Header
		if !header.Infomask.Has(XMAX_IS_MULTI) || header.Xmax == TransactionId(7) {
			t.Fatalf("MultiXact should have been rewritten: %+v", header)
		}
		members, ok := store.GetMembers(MultiXactId(header.Xmax))
		if !ok || len(members) != 2 {
			t.Fatalf("rewritten members = %+v", members)
		}
		if members[0].Xid != 22 || members[1].Xid != 30 || result.Rewritten != 1 {
			t.Fatalf("unexpected rewritten list %+v", members)
		}
	})

	t.Run("all old locks clear xmax", func(t *testing.T) {
		store := MultiXactMap{
			5: {
				{Xid: 20, Status: MultiXactStatusShare},
				{Xid: 30, Status: MultiXactStatusKeyShare},
			},
		}
		relation := &HeapRelation{
			RelFrozenXid: 5,
			Tuples:       []HeapTuple{NewHeapTuple(multiXactHeader(10, 5), nil)},
		}
		snapshot := NewSnapshot(3, 100, nil, 0)
		before := HeapTupleSatisfiesMVCC(&relation.Tuples[0].Header, snapshot, clog, store, nil)

		Vacuum(relation, VacuumOptions{OldestXmin: 100}, clog, store)
		header := relation.Tuples[0].Header
		if header.Xmax != InvalidTransactionId || header.Infomask.Has(XMAX_IS_MULTI) {
			t.Fatalf("xmax was not cleared: %+v", header)
		}
		after := HeapTupleSatisfiesMVCC(&relation.Tuples[0].Header, snapshot, clog, store, nil)
		if before != after || !before {
			t.Fatalf("visibility changed from %v to %v", before, after)
		}
	})

	t.Run("aborted members and locks clear xmax", func(t *testing.T) {
		store := MultiXactMap{
			9: {
				{Xid: 20, Status: MultiXactStatusShare},
				{Xid: 21, Status: MultiXactStatusNoKeyUpdate},
			},
		}
		relation := &HeapRelation{
			RelFrozenXid: 5,
			Tuples:       []HeapTuple{NewHeapTuple(multiXactHeader(10, 9), nil)},
		}

		Vacuum(relation, VacuumOptions{OldestXmin: 25}, clog, store)
		header := relation.Tuples[0].Header
		if header.Xmax != InvalidTransactionId || header.Infomask.Has(XMAX_IS_MULTI) {
			t.Fatalf("xmax was not cleared: %+v", header)
		}
	})
}

func TestVacuumClearsAbortedNonLockXmax(t *testing.T) {
	clog := CLOGMap{10: COMMITTED, 21: ABORTED}
	relation := &HeapRelation{
		RelFrozenXid: 5,
		Tuples: []HeapTuple{
			NewHeapTuple(vacuumHeader(10, 21, 0), nil),
		},
	}

	result := Vacuum(relation, VacuumOptions{OldestXmin: 25}, clog, nil)
	header := relation.Tuples[0].Header
	if header.Xmax != InvalidTransactionId || result.Rewritten != 1 {
		t.Fatalf("aborted xmax was not cleaned: %+v rewritten=%d", header, result.Rewritten)
	}
}

func TestVacuumMinMultiXactWatermark(t *testing.T) {
	clog := CLOGMap{10: COMMITTED}
	store := MultiXactMap{
		10: {{Xid: 20, Status: MultiXactStatusShare}},
		30: {{Xid: 21, Status: MultiXactStatusShare}},
		40: {{Xid: 22, Status: MultiXactStatusShare}},
	}
	relation := &HeapRelation{
		RelFrozenXid: 5,
		RelMinMXid:   5,
		Tuples: []HeapTuple{
			NewHeapTuple(multiXactHeader(10, 30), nil),
			NewHeapTuple(multiXactHeader(10, 40), nil),
		},
	}

	result := Vacuum(relation, VacuumOptions{
		OldestXmin:      5,
		MultiXactCutoff: 20,
		OldestMxact:     50,
	}, clog, store)
	if result.NewRelMinMXid != 20 {
		t.Fatalf("relminmxid = %v, want cutoff 20", result.NewRelMinMXid)
	}

	relation.RelMinMXid = 5
	relation.Tuples = append(relation.Tuples, NewHeapTuple(multiXactHeader(10, 10), nil))
	result = Vacuum(relation, VacuumOptions{
		OldestXmin:      5,
		MultiXactCutoff: 20,
		OldestMxact:     50,
	}, clog, store)
	if result.NewRelMinMXid != 10 {
		t.Fatalf("relminmxid = %v, want surviving mxid 10", result.NewRelMinMXid)
	}

	relation.RelMinMXid = 5
	result = Vacuum(relation, VacuumOptions{
		OldestXmin:       5,
		MultiXactCutoff:  20,
		OldestMxact:      50,
		ActiveMultiXacts: []MultiXactId{8},
	}, clog, store)
	if result.NewRelMinMXid != 8 {
		t.Fatalf("relminmxid = %v, want active mxid 8", result.NewRelMinMXid)
	}
}
