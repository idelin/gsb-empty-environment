package quorum

import (
	"errors"
	"fmt"
	"path/filepath"
	"strings"
	"testing"
)

func TestCRC32CKnownVector(t *testing.T) {
	// Standard Castagnoli CRC32 check value for "123456789".
	if got := CRC32C([]byte("123456789")); got != 0xe3069283 {
		t.Fatalf("CRC32C mismatch: got %08x want e3069283", got)
	}
}

func TestVersionOrdering(t *testing.T) {
	cases := []struct {
		a, b Version
		want int
	}{
		{Version{1, 1}, Version{1, 2}, -1},
		{Version{1, 99}, Version{2, 0}, -1},
		{Version{2, 0}, Version{1, 99}, 1},
		{Version{3, 7}, Version{3, 7}, 0},
	}
	for _, tc := range cases {
		if got := tc.a.Compare(tc.b); got != tc.want {
			t.Fatalf("%s compare %s = %d want %d", tc.a, tc.b, got, tc.want)
		}
	}
}

func TestNewRecordCopiesPayloadAndVerifies(t *testing.T) {
	payload := []byte("block-data")
	rec := NewRecord("vol1/blk0", Version{2, 3}, payload)
	payload[0] = 'X'
	if string(rec.Data) != "block-data" {
		t.Fatalf("record did not copy payload: %q", rec.Data)
	}
	if rec.CRC32C != CRC32C(rec.Data) || !rec.VerifyCRC() {
		t.Fatal("crc mismatch on freshly built record")
	}
	rec.Data[0] = 'Y'
	if rec.VerifyCRC() {
		t.Fatal("tampered record unexpectedly verifies")
	}
}

func TestMemoryStorePromiseMonotonicAndRecords(t *testing.T) {
	s := NewMemoryStore()
	if s.PromiseEpoch() != 0 {
		t.Fatal("fresh store promise should be 0")
	}
	if err := s.SetPromiseEpoch(3); err != nil {
		t.Fatal(err)
	}
	if err := s.SetPromiseEpoch(2); err == nil {
		t.Fatal("promised_epoch moved backwards without error")
	}
	rec := NewRecord("b1", Version{1, 1}, []byte("v1"))
	if err := s.Put(rec); err != nil {
		t.Fatal(err)
	}
	got, ok := s.Get("b1")
	if !ok || string(got.Data) != "v1" || got.Ver().Seq != 1 {
		t.Fatalf("unexpected record: %+v ok=%v", got, ok)
	}
	all := s.All()
	if len(all) != 1 || all[0].Block != "b1" {
		t.Fatalf("All() = %+v", all)
	}
}

func TestFileStoreDurableAcrossReopen(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "n0.state")

	s1, err := OpenFileStore(path)
	if err != nil {
		t.Fatal(err)
	}
	if err := s1.SetPromiseEpoch(7); err != nil {
		t.Fatal(err)
	}
	if err := s1.Put(NewRecord("vol/blk-1", Version{3, 9}, []byte("persisted"))); err != nil {
		t.Fatal(err)
	}
	if err := s1.Close(); err != nil {
		t.Fatal(err)
	}

	s2, err := OpenFileStore(path)
	if err != nil {
		t.Fatal(err)
	}
	defer s2.Close()
	if s2.PromiseEpoch() != 7 {
		t.Fatalf("promise not persisted: got %d want 7", s2.PromiseEpoch())
	}
	rec, ok := s2.Get("vol/blk-1")
	if !ok || rec.Epoch != 3 || rec.Seq != 9 || string(rec.Data) != "persisted" || !rec.VerifyCRC() {
		t.Fatalf("record not persisted correctly: %+v ok=%v", rec, ok)
	}
}

func newDirectNode(t *testing.T, id NodeID, n int, store Store) *Node {
	t.Helper()
	cfg := DefaultConfig(n)
	ids := make([]NodeID, n)
	for i := range ids {
		ids[i] = NodeID(fmt.Sprintf("n%d", i))
	}
	return NewNode(id, store, cfg, ids, nil)
}

// TestFenceGateRejectsStaleEpochImmediately verifies the mandated replica
// behavior: any request with epoch < promised_epoch is rejected without
// mutating state and the response carries the latest epoch.
func TestFenceGateRejectsStaleEpochImmediately(t *testing.T) {
	n := newDirectNode(t, "n1", 3, NewMemoryStore())
	if err := n.Store().SetPromiseEpoch(5); err != nil {
		t.Fatal(err)
	}
	before, _ := n.Store().Get("b")

	staleRec := NewRecord("b", Version{4, 1}, []byte("stale"))
	req := &Request{ID: 1, Kind: KindAppend, From: "n0", To: "n1", Epoch: 4,
		Record: &staleRec}
	resp := n.HandleRequest(req, 100)
	if resp.OK || !resp.RejectedByEpoch || resp.LatestEpoch != 5 {
		t.Fatalf("expected fence reject latest=5, got %+v", resp)
	}
	if _, ok := n.Store().Get("b"); ok {
		t.Fatal("rejected stale request mutated block state")
	}
	if n.Store().PromiseEpoch() != 5 {
		t.Fatal("fence rejection mutated promised_epoch")
	}
	_ = before

	// A stale read is fenced the same way.
	readResp := n.HandleRequest(&Request{ID: 2, Kind: KindRead, From: "n0", To: "n1", Epoch: 3, Block: "b"}, 100)
	if !readResp.RejectedByEpoch || readResp.LatestEpoch != 5 {
		t.Fatalf("stale read not fenced: %+v", readResp)
	}

	// A newer Prepare is accepted and durably bumps the promise.
	prep := n.HandleRequest(&Request{ID: 3, Kind: KindPrepare, From: "n2", To: "n1", Epoch: 6}, 100)
	if !prep.OK || prep.PromiseEpoch != 6 || prep.LeaseUntil != 100+n.Config().LeaseTTL {
		t.Fatalf("Prepare not accepted: %+v", prep)
	}
	if n.Store().PromiseEpoch() != 6 {
		t.Fatal("new epoch not persisted")
	}
}

func TestAppendVersionAndCRCGuards(t *testing.T) {
	n := newDirectNode(t, "n0", 3, NewMemoryStore())
	// Adopt epoch 1 through a Prepare.
	if r := n.HandleRequest(&Request{ID: 1, Kind: KindPrepare, Epoch: 1}, 0); !r.OK {
		t.Fatalf("prepare: %+v", r)
	}

	older := NewRecord("b", Version{1, 1}, []byte("old"))
	if r := n.HandleRequest(&Request{ID: 2, Kind: KindAppend, Epoch: 1, Record: &older}, 0); !r.OK {
		t.Fatalf("append older: %+v", r)
	}
	newer := NewRecord("b", Version{1, 2}, []byte("new"))
	if r := n.HandleRequest(&Request{ID: 3, Kind: KindAppend, Epoch: 1, Record: &newer}, 0); !r.OK {
		t.Fatalf("append newer: %+v", r)
	}
	// Replaying the older version must not overwrite.
	r := n.HandleRequest(&Request{ID: 4, Kind: KindAppend, Epoch: 1, Record: &older}, 0)
	if !r.OK || r.Record == nil || string(r.Record.Data) != "new" {
		t.Fatalf("older replay overwrote newer state: %+v", r)
	}
	got, _ := n.Store().Get("b")
	if string(got.Data) != "new" || got.Seq != 2 {
		t.Fatalf("store state wrong: %+v", got)
	}

	// Corrupt payload with bad checksum is rejected.
	bad := NewRecord("c", Version{1, 1}, []byte("x"))
	bad.CRC32C = 12345
	cr := n.HandleRequest(&Request{ID: 5, Kind: KindAppend, Epoch: 1, Record: &bad}, 0)
	if cr.OK || !strings.Contains(cr.Err, ErrCRC.Error()) {
		t.Fatalf("corrupt record accepted: %+v", cr)
	}
	if _, ok := n.Store().Get("c"); ok {
		t.Fatal("corrupt record was persisted")
	}
}

func TestLinearizabilityCheckerSelfTest(t *testing.T) {
	// Legal history: W1="a" completes before R1 invokes; R1 returns "a".
	legal := RegisterHistory{Block: "b", Initial: "", Ops: []LinOp{
		{ID: 1, Write: true, Value: "a", InvokeSeq: 1, CompleteSeq: 2},
		{ID: 2, Write: false, Value: "a", InvokeSeq: 3, CompleteSeq: 4},
	}}
	if witness, err := CheckRegister(legal); err != nil {
		t.Fatalf("legal history rejected: %v\nwitness=%v", err, witness)
	}

	// Real-time violation: W1 completes before R invokes, but R returns the
	// initial empty value.
	staleRead := RegisterHistory{Block: "b", Initial: "", Ops: []LinOp{
		{ID: 1, Write: true, Value: "a", InvokeSeq: 1, CompleteSeq: 2},
		{ID: 2, Write: false, Value: "", InvokeSeq: 3, CompleteSeq: 4},
	}}
	if _, err := CheckRegister(staleRead); err == nil {
		t.Fatal("stale read after completed write accepted as linearizable")
	}

	// Impossible value: a read returns a value no write ever produced.
	phantom := RegisterHistory{Block: "b", Initial: "", Ops: []LinOp{
		{ID: 1, Write: true, Value: "a", InvokeSeq: 1, CompleteSeq: 4},
		{ID: 2, Write: false, Value: "phantom", InvokeSeq: 2, CompleteSeq: 3},
	}}
	if _, err := CheckRegister(phantom); err == nil {
		t.Fatal("phantom read value accepted")
	}

	// Concurrent writes/reads with a valid interleaving must pass.
	concurrent := RegisterHistory{Block: "b", Initial: "init", Ops: []LinOp{
		{ID: 1, Write: true, Value: "w1", InvokeSeq: 1, CompleteSeq: 6},
		{ID: 2, Write: true, Value: "w2", InvokeSeq: 2, CompleteSeq: 7},
		{ID: 3, Write: false, Value: "w2", InvokeSeq: 3, CompleteSeq: 8},
		{ID: 4, Write: false, Value: "init", InvokeSeq: 4, CompleteSeq: 9},
	}}
	witness, err := CheckRegister(concurrent)
	if err != nil {
		t.Fatalf("concurrent legal history rejected: %v", err)
	}
	t.Logf("concurrent witness: %s", FormatWitness(concurrent, witness))
}

func TestFenceErrorClassification(t *testing.T) {
	err := &FenceError{Node: "n2", RequestEpoch: 1, LatestEpoch: 3}
	fence, ok := IsFenceError(err)
	if !ok || fence.LatestEpoch != 3 {
		t.Fatalf("IsFenceError failed: %v ok=%v", fence, ok)
	}
	if _, ok := IsFenceError(errors.New("other")); ok {
		t.Fatal("non-fence error classified as fence")
	}
}
