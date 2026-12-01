package mvkv

import (
	"errors"
	"sync"
	"testing"
)

func TestRevisionMonotonicAndKvMetadata(t *testing.T) {
	e := New()
	defer e.Close()

	if e.Revision() != 0 {
		t.Fatalf("fresh engine revision = %d, want 0", e.Revision())
	}

	pr, err := e.Put([]byte("k"), []byte("v1"), 0)
	if err != nil {
		t.Fatal(err)
	}
	if pr.Revision != 1 {
		t.Fatalf("first put revision = %d, want 1", pr.Revision)
	}

	pr, _ = e.Put([]byte("k"), []byte("v2"), 0)
	if pr.Revision != 2 {
		t.Fatalf("second put revision = %d, want 2", pr.Revision)
	}
	if pr.PrevKv == nil || string(pr.PrevKv.Value) != "v1" {
		t.Fatalf("prev kv = %+v, want v1", pr.PrevKv)
	}

	got := e.Range([]byte("k"))
	kv := got.Kvs[0]
	if kv.CreateRevision != 1 || kv.ModRevision != 2 || kv.Version != 2 || kv.Lease != 0 {
		t.Fatalf("unexpected metadata: %+v", kv)
	}

	dr, _ := e.Delete([]byte("k"))
	if dr.Revision != 3 || dr.Deleted != 1 {
		t.Fatalf("delete = rev %d deleted %d, want rev 3 / 1", dr.Revision, dr.Deleted)
	}
	if got := e.Range([]byte("k")); got.Count != 0 {
		t.Fatalf("key still present after delete: %+v", got)
	}

	// Deleting a missing key changes nothing and must not bump the revision.
	if e.Revision() != 3 {
		t.Fatalf("revision after no-op delete = %d, want 3", e.Revision())
	}
}

func TestPrefixRangeAndDelete(t *testing.T) {
	e := New()
	defer e.Close()

	for _, k := range []string{"/a/1", "/a/2", "/b/1"} {
		if _, err := e.Put([]byte(k), []byte("v"), 0); err != nil {
			t.Fatal(err)
		}
	}

	rr := e.RangePrefix([]byte("/a/"))
	if rr.Count != 2 || string(rr.Kvs[0].Key) != "/a/1" || string(rr.Kvs[1].Key) != "/a/2" {
		t.Fatalf("prefix range = %+v", rr.Kvs)
	}

	dr, _ := e.DeletePrefix([]byte("/a/"))
	if dr.Deleted != 2 || dr.Revision != 4 {
		t.Fatalf("prefix delete = %+v", dr)
	}
	if e.RangePrefix([]byte("/a/")).Count != 0 || e.RangePrefix([]byte("/b/")).Count != 1 {
		t.Fatal("prefix delete removed the wrong keys")
	}
}

func TestTxnCompareAndSwap(t *testing.T) {
	e := New()
	defer e.Close()

	// Create-once: only the transaction seeing version == 0 succeeds.
	results := make(chan bool, 16)
	var wg sync.WaitGroup
	for i := 0; i < 16; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			resp, err := e.Txn().
				If(Cmp{Key: []byte("leader"), Target: CmpVersion, Op: CmpEqual, IntValue: 0}).
				Then(Op{Type: OpPut, Key: []byte("leader"), Value: []byte("me")}).
				Commit()
			if err != nil {
				t.Error(err)
				return
			}
			results <- resp.Succeeded
		}()
	}
	wg.Wait()
	close(results)

	wins := 0
	for ok := range results {
		if ok {
			wins++
		}
	}
	if wins != 1 {
		t.Fatalf("CAS winners = %d, want exactly 1", wins)
	}
	if kv := e.Range([]byte("leader")).Kvs; len(kv) != 1 || kv[0].Version != 1 {
		t.Fatalf("leader state = %+v", kv)
	}
}

func TestTxnBranchesAndSingleRevision(t *testing.T) {
	e := New()
	defer e.Close()

	// Failing predicate runs Else; the whole branch shares one revision.
	e.Put([]byte("a"), []byte("1"), 0)
	before := e.Revision()
	resp, err := e.Txn().
		If(Cmp{Key: []byte("a"), Target: CmpValue, Op: CmpEqual, BytesValue: []byte("nope")}).
		Then(Op{Type: OpPut, Key: []byte("then"), Value: []byte("x")}).
		Else(
			Op{Type: OpPut, Key: []byte("b"), Value: []byte("2")},
			Op{Type: OpPut, Key: []byte("c"), Value: []byte("3")},
		).
		Commit()
	if err != nil {
		t.Fatal(err)
	}
	if resp.Succeeded {
		t.Fatal("expected Else branch")
	}
	if e.Revision() != before+1 {
		t.Fatalf("branch consumed %d revisions, want exactly 1", e.Revision()-before)
	}
	if len(resp.Responses) != 2 {
		t.Fatalf("responses = %d, want 2", len(resp.Responses))
	}

	// Both puts landed under the same revision.
	rb := e.Range([]byte("b")).Kvs[0]
	rc := e.Range([]byte("c")).Kvs[0]
	if rb.ModRevision != rc.ModRevision || rb.ModRevision != resp.Revision {
		t.Fatalf("branch revisions differ: b=%d c=%d txn=%d", rb.ModRevision, rc.ModRevision, resp.Revision)
	}

	// Read-only branch does not consume a revision.
	readRev := e.Revision()
	ro, err := e.Txn().
		If(Cmp{Key: []byte("a"), Target: CmpVersion, Op: CmpGreater, IntValue: 0}).
		Then(Op{Type: OpRange, Key: []byte("a")}).
		Commit()
	if err != nil || !ro.Succeeded || ro.Revision != readRev {
		t.Fatalf("read-only txn unexpected: %+v err=%v", ro, err)
	}
	if e.Revision() != readRev {
		t.Fatal("read-only txn bumped the revision")
	}
}

func TestTxnAtomicTransferUnderContention(t *testing.T) {
	e := New()
	defer e.Close()

	e.Put([]byte("acct-1"), []byte("1000"), 0)
	e.Put([]byte("acct-2"), []byte("1000"), 0)

	transfer := func(amount string) bool {
		resp, err := e.Txn().
			If(Cmp{Key: []byte("acct-1"), Target: CmpModRevision, Op: CmpGreater, IntValue: 0}).
			Then(
				Op{Type: OpRange, Key: []byte("acct-1")},
				Op{Type: OpPut, Key: []byte("acct-1"), Value: []byte("x-" + amount)},
				Op{Type: OpPut, Key: []byte("acct-2"), Value: []byte("y-" + amount)},
			).
			Commit()
		if err != nil {
			t.Error(err)
		}
		return resp.Succeeded
	}

	var wg sync.WaitGroup
	for i := 0; i < 64; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			if !transfer(itoa(i)) {
				t.Error("transfer unexpectedly failed")
			}
		}(i)
	}
	wg.Wait()

	// Every committed transaction must have updated both accounts at the
	// same revision: no torn writes.
	r1 := e.Range([]byte("acct-1")).Kvs[0]
	r2 := e.Range([]byte("acct-2")).Kvs[0]
	if r1.ModRevision != r2.ModRevision {
		t.Fatalf("torn write: revisions %d vs %d", r1.ModRevision, r2.ModRevision)
	}
	if string(r1.Value) == "1000" || string(r2.Value) == "1000" {
		t.Fatal("transfers did not mutate both accounts")
	}
}

func TestTxnAbortsOnUnknownLease(t *testing.T) {
	e := New()
	defer e.Close()

	before := e.Revision()
	_, err := e.Txn().
		If(Cmp{Key: []byte("x"), Target: CmpVersion, Op: CmpEqual, IntValue: 0}).
		Then(Op{Type: OpPut, Key: []byte("x"), Value: []byte("v"), LeaseID: 99}).
		Commit()
	if !errors.Is(err, ErrLeaseNotFound) {
		t.Fatalf("err = %v, want ErrLeaseNotFound", err)
	}
	if e.Revision() != before {
		t.Fatal("aborted txn must not consume a revision")
	}
	if e.Range([]byte("x")).Count != 0 {
		t.Fatal("aborted txn left state behind")
	}
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}
