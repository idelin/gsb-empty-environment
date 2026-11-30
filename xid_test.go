package pgmvcc

import "testing"

func TestXidSpecialOrdering(t *testing.T) {
	normals := []TransactionId{
		FirstNormalTransactionId,
		4,
		42,
		1 << 30,
		0x80000000,
		0xfffffffe,
		0xffffffff,
	}

	for _, xid := range normals {
		if !xid.IsNormal() {
			t.Fatalf("%v should be a normal xid", xid)
		}
		if !XidPrecedes(FrozenTransactionId, xid) {
			t.Fatalf("Frozen should precede %v", xid)
		}
		if XidPrecedes(xid, FrozenTransactionId) {
			t.Fatalf("%v must not precede Frozen", xid)
		}
	}

	if !XidPrecedes(InvalidTransactionId, BootstrapTransactionId) ||
		!XidPrecedes(BootstrapTransactionId, FrozenTransactionId) {
		t.Fatal("reserved ids must be ordered Invalid < Bootstrap < Frozen")
	}
}

func TestXidWrapComparisonAndAge(t *testing.T) {
	const nearMax TransactionId = 0xfffffff0

	if !XidPrecedes(nearMax, FirstNormalTransactionId) {
		t.Fatal("0xfffffff0 must precede 3 across the wrap boundary")
	}
	if XidPrecedes(FirstNormalTransactionId, nearMax) {
		t.Fatal("3 must not precede 0xfffffff0 across the wrap boundary")
	}
	if !XidPrecedes(0xffffffff, FirstNormalTransactionId) {
		t.Fatal("0xffffffff must precede 3")
	}
	if got, want := XidAge(FirstNormalTransactionId, nearMax), uint32(19); got != want {
		t.Fatalf("XidAge(3, 0xfffffff0) = %d, want %d", got, want)
	}
	if got, want := XidAge(nearMax, FirstNormalTransactionId), ^uint32(18); got != want {
		t.Fatalf("XidAge(0xfffffff0, 3) = %d, want %d", got, want)
	}

	if got := XidNext(0xffffffff); got != FirstNormalTransactionId {
		t.Fatalf("XidNext(0xffffffff) = %v, want 3", got)
	}
	if got := XidNext(FrozenTransactionId); got != FirstNormalTransactionId {
		t.Fatalf("XidNext(Frozen) = %v, want 3", got)
	}
	if got := XidPredecessor(FirstNormalTransactionId); got != 0xffffffff {
		t.Fatalf("XidPredecessor(3) = %v, want 0xffffffff", got)
	}

	// Exactly opposite ids are ambiguous on a circle; neither direction may
	// claim precedence.
	a := TransactionId(10)
	b := TransactionId(uint32(a) + 1<<31)
	if XidPrecedes(a, b) || XidPrecedes(b, a) {
		t.Fatal("opposite xids must not have a precedence relation")
	}
}

func TestSnapshotWrapAndXip(t *testing.T) {
	snapshot := NewSnapshot(
		TransactionId(0xfffffff0),
		TransactionId(5),
		[]TransactionId{0xfffffff2, 4},
		7,
	)

	tests := []struct {
		xid        TransactionId
		inProgress bool
	}{
		{0xffffffef, false},
		{0xfffffff0, false},
		{0xfffffff1, false},
		{0xfffffff2, true},
		{0xffffffff, false},
		{3, false},
		{4, true},
		{5, true},
		{6, true},
		{FrozenTransactionId, false},
		{InvalidTransactionId, false},
	}

	for _, test := range tests {
		if got := snapshot.XidInProgress(test.xid); got != test.inProgress {
			t.Errorf("XidInProgress(%v) = %v, want %v", test.xid, got, test.inProgress)
		}
	}

	copySnapshot := snapshot.Clone()
	copySnapshot.Xip[0] = 77
	if snapshot.Xip[0] != 0xfffffff2 {
		t.Fatal("snapshot xip must be defensively copied")
	}
}
