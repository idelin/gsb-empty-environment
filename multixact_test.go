package pgmvcc

import "testing"

func multiXactHeader(xmin TransactionId, mxid MultiXactId) HeapTupleHeader {
	return HeapTupleHeader{
		Xmin:     xmin,
		Xmax:     TransactionId(mxid),
		Infomask: XMAX_IS_MULTI,
	}
}

func TestMultiXactVisibilityLockAndUpdateMix(t *testing.T) {
	clog := CLOGMap{
		10:  COMMITTED,
		90:  COMMITTED,
		91:  COMMITTED,
		100: COMMITTED,
		101: ABORTED,
		102: IN_PROGRESS,
	}
	store := MultiXactMap{
		1: {
			{Xid: 90, Status: MultiXactStatusShare},
			{Xid: 91, Status: MultiXactStatusKeyShare},
			{Xid: 100, Status: MultiXactStatusForUpdate},
		},
		2: {
			{Xid: 90, Status: MultiXactStatusShare},
			{Xid: 101, Status: MultiXactStatusNoKeyUpdate},
		},
		3: {
			{Xid: 90, Status: MultiXactStatusShare},
			{Xid: 102, Status: MultiXactStatusForUpdate},
		},
		4: {
			{Xid: 90, Status: MultiXactStatusShare},
			{Xid: 91, Status: MultiXactStatusKeyShare},
		},
	}

	tests := []struct {
		name     string
		mxid     MultiXactId
		snapshot *Snapshot
		mask     InfoMask
		want     bool
	}{
		{
			name:     "committed updater deletes despite share locks",
			mxid:     1,
			snapshot: NewSnapshot(3, 200, nil, 5),
			want:     false,
		},
		{
			name:     "updater still in snapshot does not delete",
			mxid:     1,
			snapshot: NewSnapshot(3, 200, []TransactionId{100}, 5),
			want:     true,
		},
		{
			name:     "aborted updater does not delete",
			mxid:     2,
			snapshot: NewSnapshot(3, 200, nil, 5),
			want:     true,
		},
		{
			name:     "in-progress updater does not delete",
			mxid:     3,
			snapshot: NewSnapshot(3, 200, nil, 5),
			want:     true,
		},
		{
			name:     "only row locks do not delete",
			mxid:     4,
			snapshot: NewSnapshot(3, 200, nil, 5),
			want:     true,
		},
		{
			name:     "lock-only infomask wins",
			mxid:     1,
			snapshot: NewSnapshot(3, 200, nil, 5),
			mask:     XMAX_IS_LOCK_ONLY,
			want:     true,
		},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			header := multiXactHeader(10, test.mxid)
			header.Infomask |= test.mask
			got := HeapTupleSatisfiesMVCC(&header, test.snapshot, clog, store, nil)
			if got != test.want {
				t.Fatalf("visible = %v, want %v", got, test.want)
			}
		})
	}
}

func TestMultiXactSelfUpdateUsesCommandID(t *testing.T) {
	const currentXid TransactionId = 50
	clog := CLOGMap{10: COMMITTED, currentXid: IN_PROGRESS}
	store := MultiXactMap{
		7: {
			{Xid: 40, Status: MultiXactStatusShare},
			{Xid: currentXid, Status: MultiXactStatusForUpdate, CID: 3},
		},
	}
	tx := &TransactionContext{CurrentXid: currentXid}

	header := multiXactHeader(10, 7)
	if HeapTupleSatisfiesMVCC(&header, testSnapshot(5), clog, store, tx) {
		t.Fatal("own update from an earlier command must hide the tuple")
	}
	if !HeapTupleSatisfiesMVCC(&header, testSnapshot(3), clog, store, tx) {
		t.Fatal("own update at the snapshot command must remain visible")
	}

	// If the MultiXact has no per-member cid, the tuple header's cmax is used.
	header.Cmax = 4
	store[8] = []MultiXactMember{
		{Xid: currentXid, Status: MultiXactStatusNoKeyUpdate},
	}
	header.Xmax = TransactionId(8)
	if HeapTupleSatisfiesMVCC(&header, testSnapshot(5), clog, store, tx) {
		t.Fatal("cmax fallback must hide the tuple for an earlier command")
	}
}

func TestMultiXactMissingStoreIsConservative(t *testing.T) {
	header := multiXactHeader(10, 99)
	clog := CLOGMap{10: COMMITTED}
	if !HeapTupleSatisfiesMVCC(&header, testSnapshot(5), clog, nil, nil) {
		t.Fatal("missing MultiXact must not make a tuple disappear")
	}
	if !HeapTupleSatisfiesMVCC(&header, testSnapshot(5), clog, MultiXactMap{}, nil) {
		t.Fatal("missing MultiXact member list must not make a tuple disappear")
	}
}

func TestMultiXactHeapAllocation(t *testing.T) {
	store := NewMultiXactHeap()
	first := store.CreateMultiXact([]MultiXactMember{{Xid: 10, Status: MultiXactStatusShare}})
	second := store.CreateMultiXact([]MultiXactMember{{Xid: 11, Status: MultiXactStatusShare}})

	if first != FirstNormalMultiXactId || second != first+1 {
		t.Fatalf("unexpected allocated ids %v and %v", first, second)
	}
	members, ok := store.GetMembers(first)
	if !ok || len(members) != 1 || members[0].Xid != 10 {
		t.Fatalf("unexpected member list %+v", members)
	}
	members[0].Xid = 99
	again, _ := store.GetMembers(first)
	if again[0].Xid != 10 {
		t.Fatal("store must return a defensive copy")
	}
}
