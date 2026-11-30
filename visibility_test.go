package pgmvcc

import "testing"

func testSnapshot(curCID CommandId) *Snapshot {
	return NewSnapshot(3, 100, nil, curCID)
}

func TestHeapTupleSatisfiesMVCCInsertAndDelete(t *testing.T) {
	clog := CLOGMap{
		10: COMMITTED,
		11: ABORTED,
		12: IN_PROGRESS,
		20: COMMITTED,
		21: ABORTED,
		22: IN_PROGRESS,
	}
	snapshot := NewSnapshot(3, 100, []TransactionId{20}, 10)

	tests := []struct {
		name     string
		header   HeapTupleHeader
		snapshot *Snapshot
		want     bool
	}{
		{
			name:   "committed insert",
			header: NewHeapTupleHeader(10, 0, 0, 0),
			want:   true,
		},
		{
			name:   "aborted insert",
			header: NewHeapTupleHeader(11, 0, 0, 0),
			want:   false,
		},
		{
			name:   "in-progress insert",
			header: NewHeapTupleHeader(12, 0, 0, 0),
			want:   false,
		},
		{
			name:   "frozen insert",
			header: NewHeapTupleHeader(FrozenTransactionId, 0, 0, 0),
			want:   true,
		},
		{
			name:   "frozen hint wins across wrap",
			header: NewHeapTupleHeader(0xfffffff0, 0, 0, XMIN_FROZEN),
			want:   true,
		},
		{
			name:   "bootstrap insert",
			header: NewHeapTupleHeader(BootstrapTransactionId, 0, 0, 0),
			want:   true,
		},
		{
			name:   "invalid insert",
			header: NewHeapTupleHeader(InvalidTransactionId, 0, 0, 0),
			want:   false,
		},
		{
			name:     "committed delete not in snapshot",
			header:   NewHeapTupleHeader(10, 20, 0, 0),
			snapshot: NewSnapshot(3, 100, nil, 10),
			want:     false,
		},
		{
			name:   "committed delete still in snapshot",
			header: NewHeapTupleHeader(10, 20, 0, 0),
			want:   true,
		},
		{
			name:   "aborted delete",
			header: NewHeapTupleHeader(10, 21, 0, 0),
			want:   true,
		},
		{
			name:   "in-progress delete",
			header: NewHeapTupleHeader(10, 22, 0, 0),
			want:   true,
		},
		{
			name:   "lock-only xmax",
			header: NewHeapTupleHeader(10, 20, 0, XMAX_IS_LOCK_ONLY),
			want:   true,
		},
		{
			name:   "XMAX_INVALID",
			header: NewHeapTupleHeader(10, 20, 0, XMAX_INVALID),
			want:   true,
		},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			useSnapshot := test.snapshot
			if useSnapshot == nil {
				useSnapshot = snapshot
			}
			got := HeapTupleSatisfiesMVCC(&test.header, useSnapshot, clog, nil, nil)
			if got != test.want {
				t.Fatalf("visible = %v, want %v", got, test.want)
			}
		})
	}

	// A transaction at or above the snapshot xmax was in progress.
	header := NewHeapTupleHeader(100, 0, 0, 0)
	if HeapTupleSatisfiesMVCC(&header, snapshot, CLOGMap{100: COMMITTED}, nil, nil) {
		t.Fatal("xid >= snapshot xmax must be treated as in progress")
	}
}

func TestHeapTupleSatisfiesMVCCCommandIDs(t *testing.T) {
	const currentXid TransactionId = 50
	snapshot := testSnapshot(5)
	clog := CLOGMap{10: COMMITTED, 50: IN_PROGRESS, 51: IN_PROGRESS, 52: ABORTED}
	tx := &TransactionContext{CurrentXid: currentXid, SubXids: []TransactionId{51, 52}}

	tests := []struct {
		name   string
		header HeapTupleHeader
		want   bool
	}{
		{
			name:   "own insert before snapshot command",
			header: NewHeapTupleHeader(50, 0, 4, 0),
			want:   true,
		},
		{
			name:   "own insert at snapshot command",
			header: NewHeapTupleHeader(50, 0, 5, 0),
			want:   false,
		},
		{
			name:   "own insert after snapshot command",
			header: NewHeapTupleHeader(50, 0, 6, 0),
			want:   false,
		},
		{
			name: "own delete before snapshot command",
			header: HeapTupleHeader{
				Xmin: 50, Xmax: 50, Cmin: 2, Cmax: 3,
			},
			want: false,
		},
		{
			name: "own delete at snapshot command",
			header: HeapTupleHeader{
				Xmin: 50, Xmax: 50, Cmin: 2, Cmax: 5,
			},
			want: true,
		},
		{
			name: "own delete after snapshot command",
			header: HeapTupleHeader{
				Xmin: 50, Xmax: 50, Cmin: 2, Cmax: 6,
			},
			want: true,
		},
		{
			name:   "active subtransaction insert",
			header: NewHeapTupleHeader(51, 0, 3, 0),
			want:   true,
		},
		{
			name:   "aborted subtransaction insert",
			header: NewHeapTupleHeader(52, 0, 3, 0),
			want:   false,
		},
		{
			name: "aborted subtransaction delete",
			header: HeapTupleHeader{
				Xmin: 10, Xmax: 52, Cmin: 0, Cmax: 0,
			},
			want: true,
		},
		{
			name: "active subtransaction delete before snapshot command",
			header: HeapTupleHeader{
				Xmin: 10, Xmax: 51, Cmin: 0, Cmax: 4,
			},
			want: false,
		},
		{
			name: "active subtransaction delete after snapshot command",
			header: HeapTupleHeader{
				Xmin: 10, Xmax: 51, Cmin: 0, Cmax: 6,
			},
			want: true,
		},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			got := HeapTupleSatisfiesMVCC(&test.header, snapshot, clog, nil, tx)
			if got != test.want {
				t.Fatalf("visible = %v, want %v", got, test.want)
			}
		})
	}
}

func TestHeapTupleSatisfiesMVCCWrap(t *testing.T) {
	snapshot := NewSnapshot(0xfffffff0, 5, []TransactionId{0xfffffff2, 4}, 0)
	clog := CLOGMap{
		0xfffffff0: COMMITTED,
		0xfffffff1: COMMITTED,
		0xfffffff2: IN_PROGRESS,
		0xffffffff: COMMITTED,
		3:          COMMITTED,
		4:          IN_PROGRESS,
		5:          COMMITTED,
	}

	tests := []struct {
		xid  TransactionId
		want bool
	}{
		{0xfffffff0, true},
		{0xfffffff1, true},
		{0xfffffff2, false},
		{0xffffffff, true},
		{3, true},
		{4, false},
		{5, false},
	}

	for _, test := range tests {
		header := NewHeapTupleHeader(test.xid, 0, 0, 0)
		if got := HeapTupleSatisfiesMVCC(&header, snapshot, clog, nil, nil); got != test.want {
			t.Errorf("xmin %v visible = %v, want %v", test.xid, got, test.want)
		}
	}
}

func TestHeapTupleVisibilityMethod(t *testing.T) {
	tuple := NewHeapTuple(NewHeapTupleHeader(10, 0, 0, 0), []byte("payload"))
	clog := CLOGMap{10: COMMITTED}
	if !tuple.Visible(testSnapshot(1), clog, nil, nil) {
		t.Fatal("committed tuple should be visible")
	}
}
