package bookkeeper

import (
	"bytes"
	"errors"
	"testing"
)

func TestBookieFencingIdempotenceAndClose(t *testing.T) {
	b := NewMemoryBookie("b0")
	ledger := LedgerID(7)

	if resp := b.AddEntry(AddEntryRequest{LedgerID: ledger, EntryID: 0, Data: []byte("a"), LAC: -1}); resp.Err != nil {
		t.Fatal(resp.Err)
	}
	if resp := b.AddEntry(AddEntryRequest{LedgerID: ledger, EntryID: 0, Data: []byte("a"), LAC: -1}); resp.Err != nil {
		t.Fatalf("idempotent add: %v", resp.Err)
	}
	if resp := b.AddEntry(AddEntryRequest{LedgerID: ledger, EntryID: 0, Data: []byte("b"), LAC: -1}); !errors.Is(resp.Err, ErrEntryConflict) {
		t.Fatalf("conflicting add = %v, want ErrEntryConflict", resp.Err)
	}

	fence := b.ReadLastAddConfirmed(ReadLastAddConfirmedRequest{
		LedgerID: ledger, Fence: true, WriterToken: 3,
	})
	if fence.Err != nil || !fence.Fenced {
		t.Fatalf("fence response = %+v", fence)
	}
	if resp := b.AddEntry(AddEntryRequest{LedgerID: ledger, EntryID: 1, Data: []byte("x"), LAC: 0, WriterToken: 2}); !errors.Is(resp.Err, ErrFenced) {
		t.Fatalf("old-token add = %v, want ErrFenced", resp.Err)
	}
	if resp := b.AddEntry(AddEntryRequest{LedgerID: ledger, EntryID: 1, Data: []byte("x"), LAC: 0, WriterToken: 3}); resp.Err != nil {
		t.Fatalf("new-token add: %v", resp.Err)
	}
	if lac, ok := b.LedgerLAC(ledger); !ok || lac != 0 {
		t.Fatalf("LAC = %d,%v, want 0,true", lac, ok)
	}

	if resp := b.CloseLedger(CloseLedgerRequest{LedgerID: ledger, LastEntryID: 1, WriterToken: 3}); resp.Err != nil {
		t.Fatal(resp.Err)
	}
	if resp := b.CloseLedger(CloseLedgerRequest{LedgerID: ledger, LastEntryID: 1, WriterToken: 3}); resp.Err != nil {
		t.Fatalf("idempotent close: %v", resp.Err)
	}
	if resp := b.AddEntry(AddEntryRequest{LedgerID: ledger, EntryID: 2, Data: []byte("y"), LAC: 1, WriterToken: 3}); !errors.Is(resp.Err, ErrFenced) && !errors.Is(resp.Err, ErrLedgerClosed) {
		t.Fatalf("post-close add = %v, want fenced/closed", resp.Err)
	}
	got := b.ReadEntry(ReadEntryRequest{LedgerID: ledger, EntryID: 0, WriterToken: 3})
	if got.Err != nil || !bytes.Equal(got.Data, []byte("a")) {
		t.Fatalf("read entry 0 = %q, %v", got.Data, got.Err)
	}
}

func TestBookieRejectsWriteBelowLAC(t *testing.T) {
	b := NewMemoryBookie("b0")
	ledger := LedgerID(9)
	if resp := b.AddEntry(AddEntryRequest{LedgerID: ledger, EntryID: 2, Data: []byte("two"), LAC: 1}); resp.Err != nil {
		t.Fatal(resp.Err)
	}
	if resp := b.AddEntry(AddEntryRequest{LedgerID: ledger, EntryID: 1, Data: []byte("one"), LAC: 0}); !errors.Is(resp.Err, ErrEntryAlreadyConfirmed) {
		t.Fatalf("write below LAC = %v, want ErrEntryAlreadyConfirmed", resp.Err)
	}
	if resp := b.AddEntry(AddEntryRequest{LedgerID: ledger, EntryID: 1, Data: []byte("one"), LAC: 0, Recovery: true}); resp.Err != nil {
		t.Fatalf("recovery write below LAC: %v", resp.Err)
	}
}

func TestBookieDownFailsAllOperations(t *testing.T) {
	b := NewMemoryBookie("b0")
	b.SetUp(false)
	if resp := b.AddEntry(AddEntryRequest{LedgerID: 1, EntryID: 0}); !errors.Is(resp.Err, ErrBookieDown) {
		t.Fatalf("add down = %v", resp.Err)
	}
	if resp := b.ReadEntry(ReadEntryRequest{LedgerID: 1, EntryID: 0}); !errors.Is(resp.Err, ErrBookieDown) {
		t.Fatalf("read down = %v", resp.Err)
	}
	if resp := b.ReadLastAddConfirmed(ReadLastAddConfirmedRequest{LedgerID: 1}); !errors.Is(resp.Err, ErrBookieDown) {
		t.Fatalf("rlac down = %v", resp.Err)
	}
	if resp := b.CloseLedger(CloseLedgerRequest{LedgerID: 1}); !errors.Is(resp.Err, ErrBookieDown) {
		t.Fatalf("close down = %v", resp.Err)
	}
}
