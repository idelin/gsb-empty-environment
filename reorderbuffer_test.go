package reorderbuffer

import (
	"errors"
	"fmt"
	"io"
	"os"
	"reflect"
	"strings"
	"testing"
)

func newTestBuffer(t *testing.T, workMem int64, confirmed LSN) (*Buffer, *MemorySpillStore) {
	t.Helper()
	store := NewMemorySpillStore()
	b, err := New(Config{
		WorkMem:           workMem,
		Store:             store,
		ConfirmedFlushLSN: confirmed,
	})
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	t.Cleanup(func() { _ = b.Close() })
	return b, store
}

func mustChange(t *testing.T, b *Buffer, ch Change) {
	t.Helper()
	if err := b.Change(ch); err != nil {
		t.Fatalf("Change(%+v): %v", ch, err)
	}
}

func mustAssign(t *testing.T, b *Buffer, parent, sub XID) {
	t.Helper()
	if err := b.Assign(parent, sub); err != nil {
		t.Fatalf("Assign(%d, %d): %v", parent, sub, err)
	}
}

func mustCommit(t *testing.T, b *Buffer, xid XID, commitLSN LSN) {
	t.Helper()
	if err := b.Commit(xid, commitLSN); err != nil {
		t.Fatalf("Commit(%d, %s): %v", xid, commitLSN, err)
	}
}

func mustSubAbort(t *testing.T, b *Buffer, xid XID) {
	t.Helper()
	if err := b.SubAbort(xid); err != nil {
		t.Fatalf("SubAbort(%d): %v", xid, err)
	}
}

func nextCommitted(t *testing.T, b *Buffer) (*Committed, []Change) {
	t.Helper()
	c, ok, err := b.Next()
	if err != nil {
		t.Fatalf("Next: %v", err)
	}
	if !ok {
		t.Fatal("Next: no committed transaction")
	}
	changes, err := c.Changes()
	if err != nil {
		t.Fatalf("Changes: %v", err)
	}
	return c, changes
}

func assertChanges(t *testing.T, got, want []Change) {
	t.Helper()
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("changes mismatch:\n got: %#v\nwant: %#v", got, want)
	}
}

func assertLSNOrder(t *testing.T, changes []Change) {
	t.Helper()
	for i := 1; i < len(changes); i++ {
		if changes[i-1].LSN > changes[i].LSN {
			t.Fatalf("changes not LSN ordered at %d: %s then %s",
				i, changes[i-1].LSN, changes[i].LSN)
		}
	}
}

func TestOrphanSubtransactionAssignAtCommit(t *testing.T) {
	b, _ := newTestBuffer(t, 0, 0)

	subInsert := Change{
		XID: 100, LSN: 1000, Kind: Insert, RelationID: 7,
		NewTuple: []byte("sub-a"),
	}
	parentUpdate := Change{
		XID: 200, LSN: 1010, Kind: Update, RelationID: 8,
		OldTuple: []byte("parent-old"), NewTuple: []byte("parent-new"),
	}
	subDelete := Change{
		XID: 100, LSN: 1020, Kind: Delete, RelationID: 7,
		OldTuple: []byte("sub-a"),
	}
	parentInsert := Change{
		XID: 200, LSN: 1030, Kind: Insert, RelationID: 8,
		NewTuple: []byte("parent-b"),
	}

	mustChange(t, b, subInsert)
	mustChange(t, b, parentUpdate)
	mustChange(t, b, subDelete)

	// Before XLOG_XACT_ASSIGNMENT arrives, the orphan subxid is staged as an
	// independent active transaction.  It must not be emitted.
	if _, ok, err := b.Next(); err != nil || ok {
		t.Fatalf("orphan subtransaction was emitted early: ok=%v err=%v", ok, err)
	}
	if got := b.Stats().ActiveTxns; got != 2 {
		t.Fatalf("ActiveTxns before Assign = %d, want 2", got)
	}

	mustAssign(t, b, 200, 100)
	if got := b.Stats().ActiveTxns; got != 2 {
		t.Fatalf("ActiveTxns after Assign = %d, want 2", got)
	}
	mustChange(t, b, parentInsert)

	if got, ok := b.OldestActiveLSN(); !ok || got != 1000 {
		t.Fatalf("OldestActiveLSN = %s, %v; want 1000, true", got, ok)
	}
	if got := b.RestartLSN(); got != 1000 {
		t.Fatalf("RestartLSN with active txn = %s, want 1000", got)
	}

	mustCommit(t, b, 200, 1100)
	c, got := nextCommitted(t, b)

	if c.XID != 200 || c.CommitLSN != 1100 || c.FirstLSN != 1000 {
		t.Fatalf("committed header = xid=%d commit=%s first=%s", c.XID, c.CommitLSN, c.FirstLSN)
	}
	if c.ChangeCount != 4 {
		t.Fatalf("ChangeCount = %d, want 4", c.ChangeCount)
	}
	assertLSNOrder(t, got)
	assertChanges(t, got, []Change{subInsert, parentUpdate, subDelete, parentInsert})

	if got := b.ConfirmedFlushLSN(); got != 1100 {
		t.Fatalf("ConfirmedFlushLSN = %s, want 1100", got)
	}
	if got := b.Stats().ActiveTxns; got != 0 {
		t.Fatalf("ActiveTxns after commit = %d, want 0", got)
	}
	if _, ok, err := b.Next(); err != nil || ok {
		t.Fatalf("unexpected extra transaction: ok=%v err=%v", ok, err)
	}
}

func nestedFixture(t *testing.T, abort XID) []Change {
	t.Helper()
	b, _ := newTestBuffer(t, 0, 0)

	// 10
	// ├── 20
	// │   ├── 30
	// │   └── 40
	// └── 50
	input := []Change{
		{XID: 10, LSN: 1000, Kind: Insert, NewTuple: []byte("root-1")},
		{XID: 20, LSN: 1010, Kind: Insert, NewTuple: []byte("child-1")},
		{XID: 30, LSN: 1020, Kind: Insert, NewTuple: []byte("grandchild-1")},
		{XID: 40, LSN: 1030, Kind: Insert, NewTuple: []byte("sibling-grandchild-1")},
		{XID: 50, LSN: 1040, Kind: Insert, NewTuple: []byte("sibling-child-1")},
		{XID: 30, LSN: 1050, Kind: Update, NewTuple: []byte("grandchild-2")},
		{XID: 20, LSN: 1060, Kind: Update, NewTuple: []byte("child-2")},
		{XID: 50, LSN: 1070, Kind: Update, NewTuple: []byte("sibling-child-2")},
		{XID: 10, LSN: 1080, Kind: Update, NewTuple: []byte("root-2")},
		{XID: 40, LSN: 1090, Kind: Update, NewTuple: []byte("sibling-grandchild-2")},
	}
	for _, ch := range input {
		mustChange(t, b, ch)
	}

	// Deliberately assign after all changes: every subtransaction starts life
	// as an orphan top-level transaction.
	mustAssign(t, b, 10, 20)
	mustAssign(t, b, 20, 30)
	mustAssign(t, b, 20, 40)
	mustAssign(t, b, 10, 50)

	switch abort {
	case 30:
		mustSubAbort(t, b, 30)
	case 20:
		mustSubAbort(t, b, 20)
	}

	mustCommit(t, b, 10, 2000)
	c, got := nextCommitted(t, b)
	if c.XID != 10 || c.CommitLSN != 2000 {
		t.Fatalf("committed header = xid=%d commit=%s", c.XID, c.CommitLSN)
	}
	assertLSNOrder(t, got)
	return got
}

func TestNestedSubAbortPartialSubtree(t *testing.T) {
	got := nestedFixture(t, 30)
	want := []Change{
		{XID: 10, LSN: 1000, Kind: Insert, NewTuple: []byte("root-1")},
		{XID: 20, LSN: 1010, Kind: Insert, NewTuple: []byte("child-1")},
		{XID: 40, LSN: 1030, Kind: Insert, NewTuple: []byte("sibling-grandchild-1")},
		{XID: 50, LSN: 1040, Kind: Insert, NewTuple: []byte("sibling-child-1")},
		{XID: 20, LSN: 1060, Kind: Update, NewTuple: []byte("child-2")},
		{XID: 50, LSN: 1070, Kind: Update, NewTuple: []byte("sibling-child-2")},
		{XID: 10, LSN: 1080, Kind: Update, NewTuple: []byte("root-2")},
		{XID: 40, LSN: 1090, Kind: Update, NewTuple: []byte("sibling-grandchild-2")},
	}
	assertChanges(t, got, want)
}

func TestNestedSubAbortRemovesDescendants(t *testing.T) {
	got := nestedFixture(t, 20)
	want := []Change{
		{XID: 10, LSN: 1000, Kind: Insert, NewTuple: []byte("root-1")},
		{XID: 50, LSN: 1040, Kind: Insert, NewTuple: []byte("sibling-child-1")},
		{XID: 50, LSN: 1070, Kind: Update, NewTuple: []byte("sibling-child-2")},
		{XID: 10, LSN: 1080, Kind: Update, NewTuple: []byte("root-2")},
	}
	assertChanges(t, got, want)
}

func TestSubAbortBeforeAssignDoesNotResurrect(t *testing.T) {
	b, _ := newTestBuffer(t, 0, 0)
	mustChange(t, b, Change{XID: 30, LSN: 1000, Kind: Insert, NewTuple: []byte("discard")})
	mustSubAbort(t, b, 30)
	if got := b.Stats().ActiveTxns; got != 0 {
		t.Fatalf("ActiveTxns after orphan SubAbort = %d, want 0", got)
	}

	mustChange(t, b, Change{XID: 10, LSN: 1010, Kind: Insert, NewTuple: []byte("keep")})
	mustAssign(t, b, 10, 30) // late assignment of an already-aborted subxid
	mustCommit(t, b, 10, 1100)
	_, got := nextCommitted(t, b)
	want := []Change{{XID: 10, LSN: 1010, Kind: Insert, NewTuple: []byte("keep")}}
	assertChanges(t, got, want)
}

func TestAbortedChangesProduceNoOutput(t *testing.T) {
	b, _ := newTestBuffer(t, 0, 0)
	mustChange(t, b, Change{XID: 1, LSN: 1000, Kind: Insert, NewTuple: []byte("root")})
	mustChange(t, b, Change{XID: 2, LSN: 1010, Kind: Insert, NewTuple: []byte("child")})
	mustAssign(t, b, 1, 2)
	mustSubAbort(t, b, 2)

	// Root had one change, so it is not empty.  A second scenario removes the
	// root's own change too by aborting the whole root and committing nothing.
	mustCommit(t, b, 1, 1100)
	_, got := nextCommitted(t, b)
	assertChanges(t, got, []Change{{XID: 1, LSN: 1000, Kind: Insert, NewTuple: []byte("root")}})

	mustAssign(t, b, 10, 20)
	mustChange(t, b, Change{XID: 20, LSN: 1200, Kind: Insert, NewTuple: []byte("discard")})
	mustSubAbort(t, b, 20)
	mustCommit(t, b, 10, 1300)
	if _, ok, err := b.Next(); err != nil || ok {
		t.Fatalf("empty commit produced output: ok=%v err=%v", ok, err)
	}
}

func TestSubtransactionReassignmentMovesWholeSubtree(t *testing.T) {
	b, _ := newTestBuffer(t, 0, 0)
	mustChange(t, b, Change{XID: 30, LSN: 1000, Kind: Insert, NewTuple: []byte("moving")})
	mustChange(t, b, Change{XID: 10, LSN: 1010, Kind: Insert, NewTuple: []byte("first-parent")})
	mustChange(t, b, Change{XID: 20, LSN: 1020, Kind: Insert, NewTuple: []byte("second-parent")})

	mustAssign(t, b, 10, 30)
	mustAssign(t, b, 20, 30) // reassign the orphan subtransaction

	mustCommit(t, b, 10, 1100)
	_, first := nextCommitted(t, b)
	assertChanges(t, first, []Change{
		{XID: 10, LSN: 1010, Kind: Insert, NewTuple: []byte("first-parent")},
	})

	mustCommit(t, b, 20, 1200)
	_, second := nextCommitted(t, b)
	assertChanges(t, second, []Change{
		{XID: 30, LSN: 1000, Kind: Insert, NewTuple: []byte("moving")},
		{XID: 20, LSN: 1020, Kind: Insert, NewTuple: []byte("second-parent")},
	})
}

func TestDeeplyNestedSubtransactions(t *testing.T) {
	const depth = 300
	b, _ := newTestBuffer(t, 0, 0)
	for i := 1; i <= depth; i++ {
		mustChange(t, b, Change{
			XID: XID(i), LSN: LSN(1000 + i), Kind: Insert,
			NewTuple: []byte(fmt.Sprintf("depth-%d", i)),
		})
		if i > 1 {
			mustAssign(t, b, XID(i-1), XID(i))
		}
	}
	mustCommit(t, b, 1, 10_000)
	_, got := nextCommitted(t, b)
	if len(got) != depth {
		t.Fatalf("deep tree emitted %d changes, want %d", len(got), depth)
	}
	assertLSNOrder(t, got)
	for i, ch := range got {
		if ch.XID != XID(i+1) || ch.LSN != LSN(1000+i+1) {
			t.Fatalf("deep tree change %d = xid %d lsn %s", i, ch.XID, ch.LSN)
		}
	}
}

func TestCommitLSNOrderingAcrossTransactions(t *testing.T) {
	b, _ := newTestBuffer(t, 0, 0)

	inputs := []Change{
		{XID: 1, LSN: 100, Kind: Insert, NewTuple: []byte("t1-a")},
		{XID: 2, LSN: 110, Kind: Insert, NewTuple: []byte("t2-a")},
		{XID: 3, LSN: 120, Kind: Insert, NewTuple: []byte("t3-a")},
		{XID: 1, LSN: 130, Kind: Update, NewTuple: []byte("t1-b")},
		{XID: 2, LSN: 140, Kind: Update, NewTuple: []byte("t2-b")},
		{XID: 3, LSN: 150, Kind: Update, NewTuple: []byte("t3-b")},
		{XID: 4, LSN: 160, Kind: Insert, NewTuple: []byte("sub-a")},
		{XID: 4, LSN: 170, Kind: Delete, OldTuple: []byte("sub-a")},
	}
	for _, ch := range inputs {
		mustChange(t, b, ch)
	}
	mustAssign(t, b, 1, 4)

	// Deliberately finish txn 2 before txn 1.  Emission must still be ordered
	// by commit LSN, not by Commit() arrival order.
	mustCommit(t, b, 2, 300)
	mustCommit(t, b, 1, 200)
	mustCommit(t, b, 3, 400)

	type committedTxn struct {
		xid       XID
		commitLSN LSN
		changes   []Change
	}
	var got []committedTxn
	for {
		c, ok, err := b.Next()
		if err != nil {
			t.Fatalf("Next: %v", err)
		}
		if !ok {
			break
		}
		changes, err := c.Changes()
		if err != nil {
			t.Fatalf("Changes: %v", err)
		}
		got = append(got, committedTxn{xid: c.XID, commitLSN: c.CommitLSN, changes: changes})
	}

	want := []committedTxn{
		{
			xid: 1, commitLSN: 200,
			changes: []Change{
				{XID: 1, LSN: 100, Kind: Insert, NewTuple: []byte("t1-a")},
				{XID: 1, LSN: 130, Kind: Update, NewTuple: []byte("t1-b")},
				{XID: 4, LSN: 160, Kind: Insert, NewTuple: []byte("sub-a")},
				{XID: 4, LSN: 170, Kind: Delete, OldTuple: []byte("sub-a")},
			},
		},
		{
			xid: 2, commitLSN: 300,
			changes: []Change{
				{XID: 2, LSN: 110, Kind: Insert, NewTuple: []byte("t2-a")},
				{XID: 2, LSN: 140, Kind: Update, NewTuple: []byte("t2-b")},
			},
		},
		{
			xid: 3, commitLSN: 400,
			changes: []Change{
				{XID: 3, LSN: 120, Kind: Insert, NewTuple: []byte("t3-a")},
				{XID: 3, LSN: 150, Kind: Update, NewTuple: []byte("t3-b")},
			},
		},
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("committed stream mismatch:\n got: %#v\nwant: %#v", got, want)
	}
}

func TestSpillReloadConsistencyAndHardCap(t *testing.T) {
	const (
		workMem     = 256
		txnCount    = 5
		perTxn      = 12
		payloadSize = 90
	)
	b, store := newTestBuffer(t, workMem, 0)

	expected := make(map[XID][]Change)
	lsn := LSN(1000)
	for round := 0; round < perTxn; round++ {
		for xid := XID(1); xid <= txnCount; xid++ {
			lsn += 10
			payload := fmt.Sprintf("%d-%02d-%s", xid, round,
				strings.Repeat(string(rune('a'+int(xid))), payloadSize))
			ch := Change{
				XID: xid, LSN: lsn, Kind: Insert, RelationID: uint32(xid),
				NewTuple: []byte(payload),
			}
			mustChange(t, b, ch)
			expected[xid] = append(expected[xid], ch)

			st := b.Stats()
			if st.ActiveMemBytes > workMem {
				t.Fatalf("active memory %d exceeds work_mem %d", st.ActiveMemBytes, workMem)
			}
			if st.PeakActiveMemBytes > workMem {
				t.Fatalf("peak active memory %d exceeds work_mem %d", st.PeakActiveMemBytes, workMem)
			}
		}
	}
	if st := b.Stats(); st.SpillBlocks == 0 || st.SpilledBytes == 0 {
		t.Fatalf("expected spill activity, stats=%+v", st)
	}

	for xid := XID(1); xid <= txnCount; xid++ {
		mustCommit(t, b, xid, LSN(10_000+uint64(xid)*1000))
	}

	for xid := XID(1); xid <= txnCount; xid++ {
		c, got := nextCommitted(t, b)
		if c.XID != xid {
			t.Fatalf("emission order: got xid %d, want %d", c.XID, xid)
		}
		assertLSNOrder(t, got)
		assertChanges(t, got, expected[xid])
		if c.FirstLSN != expected[xid][0].LSN {
			t.Fatalf("txn %d FirstLSN = %s, want %s", xid, c.FirstLSN, expected[xid][0].LSN)
		}
	}

	if _, ok, err := b.Next(); err != nil || ok {
		t.Fatalf("unexpected extra transaction: ok=%v err=%v", ok, err)
	}
	st := b.Stats()
	if st.ActiveMemBytes != 0 || st.SpilledBytes != 0 || st.SpillBlocks != 0 {
		t.Fatalf("spill resources not released: %+v", st)
	}
	if blocks, bytes := store.Blocks(); blocks != 0 || bytes != 0 {
		t.Fatalf("store not empty: blocks=%d bytes=%d", blocks, bytes)
	}
}

func TestOversizedChangeSpillsDirectly(t *testing.T) {
	const workMem = 128
	b, store := newTestBuffer(t, workMem, 0)
	ch := Change{
		XID: 1, LSN: 5000, Kind: Insert,
		NewTuple: []byte(strings.Repeat("x", 600)),
	}
	mustChange(t, b, ch)

	st := b.Stats()
	if st.ActiveMemBytes != 0 || st.PeakActiveMemBytes != 0 {
		t.Fatalf("oversized change touched active memory: %+v", st)
	}
	if st.SpillBlocks != 1 || st.SpilledBytes == 0 {
		t.Fatalf("oversized change was not spilled: %+v", st)
	}
	blocks, _ := store.Blocks()
	if blocks != 1 {
		t.Fatalf("store blocks = %d, want 1", blocks)
	}

	mustCommit(t, b, 1, 6000)
	c, got := nextCommitted(t, b)
	if c.ChangeCount != 1 {
		t.Fatalf("ChangeCount = %d, want 1", c.ChangeCount)
	}
	assertChanges(t, got, []Change{ch})
	if st := b.Stats(); st.SpillBlocks != 0 || st.SpilledBytes != 0 {
		t.Fatalf("spill not released: %+v", st)
	}
}

func TestSpilledSubtransactionsMergeOnCommit(t *testing.T) {
	const workMem = 220
	b, store := newTestBuffer(t, workMem, 0)
	payload := strings.Repeat("m", 120)
	input := []Change{
		{XID: 10, LSN: 1000, Kind: Insert, NewTuple: []byte(payload + "0")},
		{XID: 20, LSN: 1010, Kind: Insert, NewTuple: []byte(payload + "1")},
		{XID: 10, LSN: 1020, Kind: Update, OldTuple: []byte(payload + "0"), NewTuple: []byte(payload + "2")},
		{XID: 30, LSN: 1030, Kind: Insert, NewTuple: []byte(payload + "3")},
		{XID: 20, LSN: 1040, Kind: Update, OldTuple: []byte(payload + "1"), NewTuple: []byte(payload + "4")},
	}
	for _, ch := range input {
		mustChange(t, b, ch)
		if st := b.Stats(); st.ActiveMemBytes > workMem || st.PeakActiveMemBytes > workMem {
			t.Fatalf("memory cap violated: %+v", st)
		}
	}
	mustAssign(t, b, 10, 20)
	mustAssign(t, b, 20, 30)
	if st := b.Stats(); st.SpillBlocks == 0 {
		t.Fatalf("expected spilled subtransaction data: %+v", st)
	}

	mustCommit(t, b, 10, 2000)
	c, got := nextCommitted(t, b)
	if c.ChangeCount != len(input) || c.FirstLSN != 1000 {
		t.Fatalf("committed header = count %d first %s", c.ChangeCount, c.FirstLSN)
	}
	assertChanges(t, got, input)
	if blocks, _ := store.Blocks(); blocks != 0 {
		t.Fatalf("store blocks after consume = %d, want 0", blocks)
	}
}

func TestRestartLSNWatermark(t *testing.T) {
	b, _ := newTestBuffer(t, 0, 0)

	mustChange(t, b, Change{XID: 40, LSN: 990, Kind: Insert, NewTuple: []byte("sub")})
	mustChange(t, b, Change{XID: 50, LSN: 1000, Kind: Insert, NewTuple: []byte("b")})
	mustChange(t, b, Change{XID: 30, LSN: 1010, Kind: Insert, NewTuple: []byte("a")})
	mustAssign(t, b, 30, 40)

	if got := b.RestartLSN(); got != 990 {
		t.Fatalf("RestartLSN with active subxid = %s, want 990", got)
	}

	// Aborting the earliest subtransaction advances the watermark to the next
	// active transaction's first change.
	mustSubAbort(t, b, 40)
	if got := b.RestartLSN(); got != 1000 {
		t.Fatalf("RestartLSN after SubAbort = %s, want 1000", got)
	}

	mustCommit(t, b, 50, 1200)
	if got := b.RestartLSN(); got != 1000 {
		t.Fatalf("RestartLSN with long txn still active = %s, want 1000", got)
	}

	// Committed-but-unconsumed output still constrains restart.
	_, _ = nextCommitted(t, b) // txn 50
	if got := b.RestartLSN(); got != 1010 {
		t.Fatalf("RestartLSN after consuming txn 50 = %s, want 1010", got)
	}

	mustCommit(t, b, 30, 1300)
	if got := b.RestartLSN(); got != 1010 {
		t.Fatalf("RestartLSN with ready txn = %s, want 1010", got)
	}
	_, _ = nextCommitted(t, b) // txn 30
	if got := b.RestartLSN(); got != 1300 {
		t.Fatalf("RestartLSN after draining = %s, want 1300", got)
	}
	if got := b.ConfirmedFlushLSN(); got != 1300 {
		t.Fatalf("ConfirmedFlushLSN = %s, want 1300", got)
	}
}

func TestPartialCloseRetainsRestartWatermark(t *testing.T) {
	b, _ := newTestBuffer(t, 0, 0)
	mustChange(t, b, Change{XID: 1, LSN: 1000, Kind: Insert, NewTuple: []byte("a")})
	mustChange(t, b, Change{XID: 1, LSN: 1010, Kind: Insert, NewTuple: []byte("b")})
	mustCommit(t, b, 1, 1100)

	c, ok, err := b.Next()
	if err != nil || !ok {
		t.Fatalf("Next: ok=%v err=%v", ok, err)
	}
	if _, ok, err := c.Next(); err != nil || !ok {
		t.Fatalf("first change: ok=%v err=%v", ok, err)
	}
	if err := c.Close(); err != nil {
		t.Fatalf("partial Close: %v", err)
	}
	if got := b.ConfirmedFlushLSN(); got != 0 {
		t.Fatalf("partial close advanced ConfirmedFlushLSN to %s", got)
	}
	if got := b.RestartLSN(); got != 1000 {
		t.Fatalf("partial close RestartLSN = %s, want 1000", got)
	}
	if st := b.Stats(); st.OpenOutputs != 0 || st.ReadyTxns != 0 {
		t.Fatalf("partial close left output state: %+v", st)
	}

	// An explicit downstream acknowledgement releases the retained watermark.
	if err := b.SetConfirmedFlushLSN(1100); err != nil {
		t.Fatalf("SetConfirmedFlushLSN: %v", err)
	}
	if got := b.RestartLSN(); got != 1100 {
		t.Fatalf("RestartLSN after explicit ack = %s, want 1100", got)
	}
}

func TestCorruptSpillBlockFailsAndRetainsWatermark(t *testing.T) {
	b, store := newTestBuffer(t, 100, 0)
	mustChange(t, b, Change{
		XID: 1, LSN: 1000, Kind: Insert,
		NewTuple: []byte(strings.Repeat("c", 300)),
	})
	mustCommit(t, b, 1, 1100)

	store.mu.Lock()
	for id, data := range store.blocks {
		if len(data) > 0 {
			data[len(data)-1] ^= 0xff
		}
		store.blocks[id] = data
	}
	store.mu.Unlock()

	if _, _, err := b.Next(); !errors.Is(err, ErrSpillCorrupt) {
		t.Fatalf("Next error = %v, want ErrSpillCorrupt", err)
	}
	if st := b.Stats(); st.SpillBlocks != 0 || st.SpilledBytes != 0 {
		t.Fatalf("corrupt block was not released: %+v", st)
	}
	if got := b.RestartLSN(); got != 1000 {
		t.Fatalf("RestartLSN after spill failure = %s, want 1000", got)
	}
}

func TestConfirmedFlushFilterAndCleanup(t *testing.T) {
	b, store := newTestBuffer(t, 100, 0)

	big := func(lsn LSN) []byte {
		return []byte(fmt.Sprintf("%d-%s", lsn, strings.Repeat("z", 200)))
	}
	for i, lsn := range []LSN{1000, 1010, 1020} {
		mustChange(t, b, Change{
			XID: XID(i + 1), LSN: lsn, Kind: Insert, NewTuple: big(lsn),
		})
	}
	mustCommit(t, b, 1, 1100)
	mustCommit(t, b, 2, 1100)
	mustCommit(t, b, 3, 1201)

	if err := b.SetConfirmedFlushLSN(1100); err != nil {
		t.Fatalf("SetConfirmedFlushLSN: %v", err)
	}
	if st := b.Stats(); st.ReadyTxns != 1 {
		t.Fatalf("ReadyTxns after confirmed flush = %d, want 1", st.ReadyTxns)
	}
	if blocks, _ := store.Blocks(); blocks != 1 {
		t.Fatalf("blocks after discarding two txns = %d, want 1", blocks)
	}
	if err := b.SetConfirmedFlushLSN(1099); !errors.Is(err, ErrWatermarkRegression) {
		t.Fatalf("confirmation regression error = %v, want ErrWatermarkRegression", err)
	}

	c, got := nextCommitted(t, b)
	if c.XID != 3 || c.CommitLSN != 1201 {
		t.Fatalf("emitted txn = xid=%d commit=%s, want 3/1201", c.XID, c.CommitLSN)
	}
	if len(got) != 1 || got[0].XID != 3 {
		t.Fatalf("unexpected changes: %#v", got)
	}
	if st := b.Stats(); st.SpillBlocks != 0 || st.SpilledBytes != 0 {
		t.Fatalf("spill not released after emission: %+v", st)
	}

	// A commit exactly at ConfirmedFlushLSN is already covered and must be
	// discarded without creating output.
	mustChange(t, b, Change{XID: 4, LSN: 1030, Kind: Insert, NewTuple: big(1030)})
	mustCommit(t, b, 4, 1201)
	if st := b.Stats(); st.ReadyTxns != 0 || st.SpillBlocks != 0 {
		t.Fatalf("commit at confirmed watermark was not discarded: %+v", st)
	}

	mustChange(t, b, Change{XID: 5, LSN: 1040, Kind: Insert, NewTuple: big(1040)})
	mustCommit(t, b, 5, 1202)
	c, _ = nextCommitted(t, b)
	if c.XID != 5 {
		t.Fatalf("emitted xid = %d, want 5", c.XID)
	}
	if blocks, _ := store.Blocks(); blocks != 0 {
		t.Fatalf("store blocks = %d, want 0", blocks)
	}
}

func TestAbortReleasesAllSpillBlocks(t *testing.T) {
	b, store := newTestBuffer(t, 100, 0)
	big := func(s string) []byte { return []byte(s + strings.Repeat("q", 200)) }

	mustChange(t, b, Change{XID: 1, LSN: 1000, Kind: Insert, NewTuple: big("root")})
	mustChange(t, b, Change{XID: 2, LSN: 1010, Kind: Insert, NewTuple: big("child")})
	mustChange(t, b, Change{XID: 3, LSN: 1020, Kind: Insert, NewTuple: big("grand")})
	mustChange(t, b, Change{XID: 4, LSN: 1030, Kind: Insert, NewTuple: big("sibling")})
	mustAssign(t, b, 1, 2)
	mustAssign(t, b, 2, 3)
	mustAssign(t, b, 1, 4)

	if blocks, _ := store.Blocks(); blocks != 4 {
		t.Fatalf("blocks before SubAbort = %d, want 4", blocks)
	}
	mustSubAbort(t, b, 3)
	if blocks, _ := store.Blocks(); blocks != 3 {
		t.Fatalf("blocks after SubAbort = %d, want 3", blocks)
	}

	if err := b.Abort(1); err != nil {
		t.Fatalf("Abort: %v", err)
	}
	if _, ok, err := b.Next(); err != nil || ok {
		t.Fatalf("aborted transaction produced output: ok=%v err=%v", ok, err)
	}
	st := b.Stats()
	if st.ActiveTxns != 0 || st.ActiveMemBytes != 0 || st.SpillBlocks != 0 || st.SpilledBytes != 0 {
		t.Fatalf("abort left state behind: %+v", st)
	}
	if blocks, bytes := store.Blocks(); blocks != 0 || bytes != 0 {
		t.Fatalf("abort left store blocks: blocks=%d bytes=%d", blocks, bytes)
	}
	if got := b.RestartLSN(); got != 1030 {
		t.Fatalf("RestartLSN after full abort = %s, want 1030", got)
	}
}

type countingStore struct {
	inner   *MemorySpillStore
	creates int
	opens   int
	deletes int
}

func newCountingStore() *countingStore {
	return &countingStore{inner: NewMemorySpillStore()}
}

func (s *countingStore) Create() (SpillWriter, error) {
	s.creates++
	return s.inner.Create()
}

func (s *countingStore) Open(id string) (io.ReadCloser, error) {
	s.opens++
	return s.inner.Open(id)
}

func (s *countingStore) Delete(id string) error {
	s.deletes++
	return s.inner.Delete(id)
}

func TestInjectedStoreIsUsedAndBalanced(t *testing.T) {
	store := newCountingStore()
	b, err := New(Config{WorkMem: 100, Store: store})
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	defer b.Close()

	for i := 0; i < 6; i++ {
		xid := XID(i%2 + 1)
		mustChange(t, b, Change{
			XID: xid, LSN: LSN(1000 + i*10), Kind: Insert,
			NewTuple: []byte(strings.Repeat("y", 200)),
		})
	}
	mustCommit(t, b, 1, 2000)
	mustCommit(t, b, 2, 2100)
	for i := 0; i < 2; i++ {
		_, _ = nextCommitted(t, b)
	}

	if store.creates == 0 {
		t.Fatal("injected store was never asked to create a block")
	}
	if store.opens != store.creates {
		t.Fatalf("opened %d blocks for %d created blocks", store.opens, store.creates)
	}
	if store.deletes != store.creates {
		t.Fatalf("deleted %d blocks for %d created blocks", store.deletes, store.creates)
	}
}

func TestFileSpillStore(t *testing.T) {
	dir := t.TempDir()
	store, err := NewFileSpillStore(dir)
	if err != nil {
		t.Fatalf("NewFileSpillStore: %v", err)
	}
	defer store.Close()

	b, err := New(Config{WorkMem: 100, Store: store})
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	defer b.Close()

	var want []Change
	for i := 0; i < 5; i++ {
		ch := Change{
			XID: 9, LSN: LSN(3000 + i*10), Kind: Update,
			OldTuple: []byte(fmt.Sprintf("old-%d-%s", i, strings.Repeat("o", 100))),
			NewTuple: []byte(fmt.Sprintf("new-%d-%s", i, strings.Repeat("n", 100))),
		}
		mustChange(t, b, ch)
		want = append(want, ch)
	}
	mustCommit(t, b, 9, 4000)
	_, got := nextCommitted(t, b)
	assertChanges(t, got, want)

	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatalf("ReadDir: %v", err)
	}
	if len(entries) != 0 {
		t.Fatalf("spill directory still contains %d files", len(entries))
	}
}

type failingStore struct{}

func (failingStore) Create() (SpillWriter, error) {
	return nil, errors.New("injected create failure")
}
func (failingStore) Open(string) (io.ReadCloser, error) {
	return nil, errors.New("not implemented")
}
func (failingStore) Delete(string) error { return nil }

func TestSpillFailureDoesNotLeakTransaction(t *testing.T) {
	b, err := New(Config{WorkMem: 100, Store: failingStore{}})
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	defer b.Close()

	err = b.Change(Change{
		XID: 1, LSN: 1000, Kind: Insert,
		NewTuple: []byte(strings.Repeat("f", 300)),
	})
	if err == nil {
		t.Fatal("Change succeeded despite injected store failure")
	}
	st := b.Stats()
	if st.ActiveTxns != 0 || st.ActiveMemBytes != 0 || st.SpillBlocks != 0 {
		t.Fatalf("failed change leaked state: %+v", st)
	}
}

func TestAssignCycleRejected(t *testing.T) {
	b, _ := newTestBuffer(t, 0, 0)
	mustAssign(t, b, 1, 2)
	mustAssign(t, b, 2, 3)
	if err := b.Assign(3, 1); !errors.Is(err, ErrCycle) {
		t.Fatalf("Assign cycle error = %v, want ErrCycle", err)
	}
	if err := b.Assign(1, 1); !errors.Is(err, ErrCycle) {
		t.Fatalf("Assign self error = %v, want ErrCycle", err)
	}
}

func TestConfigAndChangeValidation(t *testing.T) {
	if _, err := New(Config{WorkMem: -1}); !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("negative WorkMem error = %v, want ErrInvalidConfig", err)
	}
	if _, err := New(Config{StartLSN: 100, ConfirmedFlushLSN: 50}); !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("confirmed before start error = %v, want ErrInvalidConfig", err)
	}

	b, _ := newTestBuffer(t, 0, 0)
	if err := b.Change(Change{XID: 1, LSN: 1000, Kind: ChangeKind(99)}); !errors.Is(err, ErrInvalidChange) {
		t.Fatalf("invalid change kind error = %v, want ErrInvalidChange", err)
	}
}
