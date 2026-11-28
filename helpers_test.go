package bookkeeper

import (
	"fmt"
	"testing"
)

func testConfig(t *testing.T) Config {
	t.Helper()
	cfg, err := NewConfig(4, 3, 2)
	if err != nil {
		t.Fatalf("NewConfig: %v", err)
	}
	return cfg
}

func entryData(id EntryID) []byte {
	return []byte(fmt.Sprintf("ledger-entry-%03d", id))
}

func mustManualWriter(t *testing.T, c *Cluster) *Writer {
	t.Helper()
	w, err := c.CreateLedgerWithOptions(testConfig(t), WriterOptions{ManualAcks: true})
	if err != nil {
		t.Fatalf("CreateLedgerWithOptions: %v", err)
	}
	return w
}

func mustAutoWriter(t *testing.T, c *Cluster) *Writer {
	t.Helper()
	w, err := c.CreateLedger(testConfig(t))
	if err != nil {
		t.Fatalf("CreateLedger: %v", err)
	}
	return w
}

func deliverAll(t *testing.T, w *Writer, id EntryID) {
	t.Helper()
	ws, err := w.PendingWriteSet(id)
	if err != nil {
		t.Fatalf("PendingWriteSet(%d): %v", id, err)
	}
	for _, bid := range ws {
		if err := w.DeliverAck(id, bid); err != nil {
			t.Fatalf("DeliverAck(%d,%s): %v", id, bid, err)
		}
	}
}

func requireLAC(t *testing.T, w *Writer, want EntryID) {
	t.Helper()
	if got := w.LAC(); got != want {
		t.Fatalf("LAC = %d, want %d", got, want)
	}
}

func requireFutureDone(t *testing.T, f *WriteFuture) {
	t.Helper()
	select {
	case <-f.Done():
	default:
		t.Fatalf("future for entry %d is not complete", f.EntryID)
	}
	if err := f.Wait(); err != nil {
		t.Fatalf("future for entry %d: %v", f.EntryID, err)
	}
}

func requireNoFutureDone(t *testing.T, f *WriteFuture) {
	t.Helper()
	select {
	case <-f.Done():
		t.Fatalf("future for entry %d completed unexpectedly: %v", f.EntryID, f.Err())
	default:
	}
}

func mustBookie(t *testing.T, c *Cluster, id BookieID) *MemoryBookie {
	t.Helper()
	b, ok := c.MemoryBookie(id)
	if !ok {
		t.Fatalf("missing bookie %s", id)
	}
	return b
}

func writeDirect(t *testing.T, b *MemoryBookie, ledger LedgerID, id EntryID, lac EntryID, data []byte) {
	t.Helper()
	resp := b.AddEntry(AddEntryRequest{
		LedgerID: ledger,
		EntryID:  id,
		Data:     append([]byte(nil), data...),
		LAC:      lac,
	})
	if resp.Err != nil {
		t.Fatalf("direct write to %s entry %d: %v", b.ID(), id, resp.Err)
	}
}
