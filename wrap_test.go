package pgmvcc

import "testing"

func TestVacuumFreezeWrapConservation(t *testing.T) {
	const freezeLimit TransactionId = 0xfffffff5
	if got := ComputeFreezeLimit(4, 15); got != freezeLimit {
		t.Fatalf("FreezeLimit = %#x, want %#x", got, freezeLimit)
	}

	clog := CLOGMap{
		0xfffffff0: COMMITTED,
		0xfffffff1: COMMITTED,
		0xfffffff2: COMMITTED,
		0xfffffff5: COMMITTED,
		3:          COMMITTED,
		5:          COMMITTED,
	}
	relation := &HeapRelation{
		Name:         "wrap",
		RelFrozenXid: InvalidTransactionId,
		Tuples: []HeapTuple{
			NewHeapTuple(vacuumHeader(0xfffffff0, 0, 0), []byte("before-0")),
			NewHeapTuple(vacuumHeader(0xfffffff2, 0, 0), []byte("before-1")),
			NewHeapTuple(vacuumHeader(3, 0, 0), []byte("after-0")),
			NewHeapTuple(vacuumHeader(0xfffffff5, 0, 0), []byte("boundary")),
			NewHeapTuple(vacuumHeader(5, 0, 0), []byte("after-1")),
			NewHeapTuple(vacuumHeader(0xfffffff1, 3, 0), []byte("dead")),
			NewHeapTuple(vacuumHeader(0xfffffff2, 5, 0), []byte("recently-dead")),
			NewHeapTuple(vacuumHeader(FrozenTransactionId, 0, XMIN_FROZEN), []byte("old-frozen")),
		},
	}

	late := NewSnapshot(4, 6, nil, 0)
	inflight := NewSnapshot(4, 7, []TransactionId{5}, 0)

	if HeapTupleSatisfiesMVCC(&relation.Tuples[5].Header, late, clog, nil, nil) ||
		HeapTupleSatisfiesMVCC(&relation.Tuples[5].Header, inflight, clog, nil, nil) {
		t.Fatal("dead tuple must be invisible before VACUUM")
	}

	type visibilityPair struct {
		late     bool
		inflight bool
	}
	before := make(map[string]visibilityPair, len(relation.Tuples))
	for index := range relation.Tuples {
		header := &relation.Tuples[index].Header
		before[string(relation.Tuples[index].Data)] = visibilityPair{
			late:     HeapTupleSatisfiesMVCC(header, late, clog, nil, nil),
			inflight: HeapTupleSatisfiesMVCC(header, inflight, clog, nil, nil),
		}
	}

	result := VacuumFreeze(relation, VacuumOptions{
		OldestXmin:  4,
		FreezeLimit: freezeLimit,
	}, clog, nil)

	if result.Removed != 1 {
		t.Fatalf("removed=%d, want 1", result.Removed)
	}
	if result.NewRelFrozenXid != freezeLimit {
		t.Fatalf("relfrozenxid = %#x, want %#x", result.NewRelFrozenXid, freezeLimit)
	}
	if result.Frozen != 3 {
		t.Fatalf("frozen=%d, want 3", result.Frozen)
	}

	for index := range relation.Tuples {
		name := string(relation.Tuples[index].Data)
		header := &relation.Tuples[index].Header
		got := visibilityPair{
			late:     HeapTupleSatisfiesMVCC(header, late, clog, nil, nil),
			inflight: HeapTupleSatisfiesMVCC(header, inflight, clog, nil, nil),
		}
		want, ok := before[name]
		if !ok {
			t.Fatalf("unexpected surviving tuple %q", name)
		}
		if got != want {
			t.Fatalf("visibility of %q changed from %+v to %+v", name, want, got)
		}
		if header.IsXminFrozen() {
			continue
		}
		if XidPrecedes(header.Xmin, result.NewRelFrozenXid) {
			t.Fatalf("relfrozenxid %#x passed unfrozen xmin %#x",
				result.NewRelFrozenXid, header.Xmin)
		}
	}

	seen := make(map[string]bool, len(relation.Tuples))
	for _, tuple := range relation.Tuples {
		seen[string(tuple.Data)] = true
	}
	if seen["dead"] {
		t.Fatal("dead tuple survived VACUUM")
	}
	for _, name := range []string{"before-0", "before-1", "recently-dead"} {
		if !seen[name] {
			t.Fatalf("tuple %q disappeared", name)
		}
	}
}
