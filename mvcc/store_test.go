package mvcc

import (
	"errors"
	"fmt"
	"testing"
)

func mustPut(t *testing.T, s *Store, key, value string) int64 {
	t.Helper()
	rev, err := s.Put([]byte(key), []byte(value), NoLease)
	if err != nil {
		t.Fatalf("Put(%s): %v", key, err)
	}
	return rev
}

func TestStoreDeleteRecreateResetsVersion(t *testing.T) {
	s := NewStore()
	mustPut(t, s, "k", "v1") // rev 1
	mustPut(t, s, "k", "v2") // rev 2

	resp, err := s.Range([]byte("k"), nil, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	kv := resp.Kvs[0]
	if kv.Version != 2 || kv.CreateRevision != 1 || kv.ModRevision != 2 {
		t.Fatalf("got %+v", kv)
	}

	if n, _, err := s.DeleteRange([]byte("k"), nil); err != nil || n != 1 {
		t.Fatalf("DeleteRange: n=%d err=%v", n, err)
	}
	resp, err = s.Range([]byte("k"), nil, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	if resp.Count != 0 {
		t.Fatalf("key should be gone, count=%d", resp.Count)
	}

	mustPut(t, s, "k", "v3") // rev 4
	resp, err = s.Range([]byte("k"), nil, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	kv = resp.Kvs[0]
	if kv.Version != 1 || kv.CreateRevision != 4 || kv.ModRevision != 4 {
		t.Fatalf("recreated key must start a new generation with Version=1, got %+v", kv)
	}

	// history across generations
	resp, err = s.Range([]byte("k"), nil, 0, 2)
	if err != nil || string(resp.Kvs[0].Value) != "v2" || resp.Kvs[0].Version != 2 {
		t.Fatalf("atRev=2: %+v err=%v", resp, err)
	}
	resp, err = s.Range([]byte("k"), nil, 0, 3)
	if err != nil || resp.Count != 0 {
		t.Fatalf("atRev=3 should be deleted: %+v err=%v", resp, err)
	}
	resp, err = s.Range([]byte("k"), nil, 0, 1)
	if err != nil || string(resp.Kvs[0].Value) != "v1" || resp.Kvs[0].Version != 1 {
		t.Fatalf("atRev=1: %+v err=%v", resp, err)
	}
}

func TestStoreRangePrefixAndLimit(t *testing.T) {
	s := NewStore()
	mustPut(t, s, "/pods/a", "1")
	mustPut(t, s, "/pods/b", "2")
	mustPut(t, s, "/pods/c", "3")
	mustPut(t, s, "/svc/x", "4")

	resp, err := s.Range([]byte("/pods/"), GetPrefixRangeEnd([]byte("/pods/")), 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	if resp.Count != 3 {
		t.Fatalf("prefix count=%d, want 3", resp.Count)
	}
	for i, kv := range resp.Kvs {
		want := fmt.Sprintf("/pods/%c", 'a'+i)
		if string(kv.Key) != want {
			t.Fatalf("kvs[%d]=%s, want %s (sorted order)", i, kv.Key, want)
		}
	}

	// half-open range [b, d)
	resp, err = s.Range([]byte("/pods/b"), []byte("/pods/d"), 0, 0)
	if err != nil || resp.Count != 2 {
		t.Fatalf("range [b,d): %+v err=%v", resp, err)
	}

	// limit caps results but Count reports the total
	resp, err = s.Range([]byte("/pods/"), GetPrefixRangeEnd([]byte("/pods/")), 2, 0)
	if err != nil || len(resp.Kvs) != 2 || resp.Count != 3 {
		t.Fatalf("limit: len=%d count=%d err=%v", len(resp.Kvs), resp.Count, err)
	}
}

func TestStoreTxnSameMainOrderedSubs(t *testing.T) {
	s := NewStore()
	resp, err := s.Txn().
		If(CompareVersion([]byte("a"), CmpEqual, 0)).
		Then(
			OpPut([]byte("a"), []byte("1")),
			OpPut([]byte("b"), []byte("2")),
			OpPut([]byte("a"), []byte("3")),
		).
		Commit()
	if err != nil {
		t.Fatal(err)
	}
	if !resp.Succeeded {
		t.Fatal("txn should succeed")
	}
	if resp.Rev != 1 {
		t.Fatalf("txn rev=%d, want 1", resp.Rev)
	}
	// all writes share main revision 1 with subs 0,1,2 in statement order
	for sub := int64(0); sub < 3; sub++ {
		if _, ok := s.data[Revision{1, sub}]; !ok {
			t.Fatalf("missing revision {1,%d}", sub)
		}
	}
	if len(s.eventLog) != 3 {
		t.Fatalf("eventLog len=%d, want 3", len(s.eventLog))
	}
	for i, ev := range s.eventLog {
		if ev.Kv.ModRevision != 1 {
			t.Fatalf("event %d has main rev %d, want 1", i, ev.Kv.ModRevision)
		}
	}
	// statement order: a=1, b=2, a=3
	if string(s.eventLog[0].Kv.Key) != "a" || string(s.eventLog[2].Kv.Key) != "a" ||
		string(s.eventLog[2].Kv.Value) != "3" {
		t.Fatalf("events out of statement order: %v", s.eventLog)
	}
	// final state of a: written twice inside one txn
	r, err := s.Range([]byte("a"), nil, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	if string(r.Kvs[0].Value) != "3" || r.Kvs[0].Version != 2 {
		t.Fatalf("a=%+v, want value=3 version=2", r.Kvs[0])
	}
}

func TestStoreTxnComparesUseBeginSnapshot(t *testing.T) {
	s := NewStore()
	mustPut(t, s, "k", "a") // rev 1

	// The compare sees ModRevision=1 even though the txn itself modifies k.
	resp, err := s.Txn().
		If(CompareModRevision([]byte("k"), CmpEqual, 1)).
		Then(OpPut([]byte("k"), []byte("b")), OpPut([]byte("k"), []byte("c"))).
		Else(OpPut([]byte("k"), []byte("bad"))).
		Commit()
	if err != nil {
		t.Fatal(err)
	}
	if !resp.Succeeded {
		t.Fatal("compare should be evaluated against the begin snapshot")
	}
	r, err := s.Range([]byte("k"), nil, 0, 0)
	if err != nil {
		t.Fatal(err)
	}
	if string(r.Kvs[0].Value) != "c" || r.Kvs[0].Version != 3 {
		t.Fatalf("k=%+v, want value=c version=3", r.Kvs[0])
	}

	// failing compare runs the else branch; reads see the begin snapshot
	resp, err = s.Txn().
		If(CompareValue([]byte("k"), CmpEqual, []byte("nope"))).
		Then(OpPut([]byte("k"), []byte("x"))).
		Else(OpGet([]byte("k"))).
		Commit()
	if err != nil {
		t.Fatal(err)
	}
	if resp.Succeeded {
		t.Fatal("compare should fail")
	}
	if got := string(resp.Responses[0].Range.Kvs[0].Value); got != "c" {
		t.Fatalf("else read got %q, want %q", got, "c")
	}
}

func TestStoreCompact(t *testing.T) {
	s := NewStore()
	mustPut(t, s, "k1", "a")                                       // 1
	mustPut(t, s, "k2", "x")                                       // 2
	mustPut(t, s, "k1", "b")                                       // 3
	if _, _, err := s.DeleteRange([]byte("k2"), nil); err != nil { // 4
		t.Fatal(err)
	}
	mustPut(t, s, "k1", "c") // 5

	if err := s.Compact(4); err != nil {
		t.Fatal(err)
	}
	if s.CompactRev() != 4 {
		t.Fatalf("compactRev=%d, want 4", s.CompactRev())
	}

	// the version alive at the compaction revision survives
	resp, err := s.Range([]byte("k1"), nil, 0, 4)
	if err != nil || string(resp.Kvs[0].Value) != "b" || resp.Kvs[0].Version != 2 {
		t.Fatalf("k1 atRev=4: %+v err=%v", resp, err)
	}
	// history before the compaction revision is gone
	if _, err := s.Range([]byte("k1"), nil, 0, 3); !errors.Is(err, ErrCompacted) {
		t.Fatalf("k1 atRev=3 should be ErrCompacted, got %v", err)
	}
	if _, err := s.Range([]byte("k2"), nil, 0, 2); !errors.Is(err, ErrCompacted) {
		t.Fatalf("k2 atRev=2 should be ErrCompacted, got %v", err)
	}
	// the tombstone at exactly the compaction revision still hides k2
	resp, err = s.Range([]byte("k2"), nil, 0, 4)
	if err != nil || resp.Count != 0 {
		t.Fatalf("k2 atRev=4 should be deleted: %+v err=%v", resp, err)
	}
	// current state is intact
	resp, err = s.Range([]byte("k1"), nil, 0, 0)
	if err != nil || string(resp.Kvs[0].Value) != "c" {
		t.Fatalf("k1 current: %+v err=%v", resp, err)
	}

	// compacting again at or below the compacted revision fails
	if err := s.Compact(4); !errors.Is(err, ErrCompacted) {
		t.Fatalf("re-compact should be ErrCompacted, got %v", err)
	}
	if err := s.Compact(100); !errors.Is(err, ErrFutureRev) {
		t.Fatalf("future compact should be ErrFutureRev, got %v", err)
	}

	// writes continue after compaction with monotonic revisions
	rev := mustPut(t, s, "k1", "d")
	if rev != 6 {
		t.Fatalf("rev=%d, want 6", rev)
	}
	resp, err = s.Range([]byte("k1"), nil, 0, 5)
	if err != nil || string(resp.Kvs[0].Value) != "c" {
		t.Fatalf("k1 atRev=5: %+v err=%v", resp, err)
	}
}

func TestStoreRangeFutureRev(t *testing.T) {
	s := NewStore()
	mustPut(t, s, "k", "v")
	if _, err := s.Range([]byte("k"), nil, 0, 10); !errors.Is(err, ErrFutureRev) {
		t.Fatalf("expected ErrFutureRev, got %v", err)
	}
}
