package changebuffer

import (
	"math/rand"
	"reflect"
	"testing"
)

func op(seq SeqNo, typ OpType, key int64, pk int64, payload ...[]byte) *Op {
	var p []byte
	if len(payload) > 0 {
		p = payload[0]
	}
	return &Op{Key: OpKey{Space: 1, Page: 7, Seq: seq}, Type: typ,
		RID: RID{Key: key, PK: pk}, Payload: cloneBytes(p), Size: RecordEncodedSize(RID{Key: key, PK: pk}, p)}
}

func TestCoalesceOpsCancellation(t *testing.T) {
	t.Run("insert mark purge cancels to purge", func(t *testing.T) {
		ops := []*Op{
			op(1, OpInsert, 1, 1, []byte("a")),
			op(2, OpDeleteMark, 1, 1),
			op(3, OpDeletePurge, 1, 1),
		}
		got := CoalesceOps(ops)
		if len(got) != 1 || got[0].Type != OpDeletePurge || got[0].Key.Seq != 3 {
			t.Fatalf("coalesce=%+v want single Purge@3", got)
		}
		if CancellationCount(ops) != 2 {
			t.Fatalf("canceled=%d want 2", CancellationCount(ops))
		}
	})
	t.Run("insert update collapses to last insert payload", func(t *testing.T) {
		ops := []*Op{
			op(1, OpInsert, 2, 1, []byte("old")),
			op(2, OpInsert, 2, 1, []byte("newer")),
			op(3, OpInsert, 2, 1, []byte("newest")),
		}
		got := CoalesceOps(ops)
		if len(got) != 1 || got[0].Type != OpInsert || string(got[0].Payload) != "newest" || got[0].Key.Seq != 3 {
			t.Fatalf("coalesce=%+v", got)
		}
	})
	t.Run("mark twice stays mark", func(t *testing.T) {
		got := CoalesceOps([]*Op{op(1, OpDeleteMark, 3, 1), op(2, OpDeleteMark, 3, 1)})
		if len(got) != 1 || got[0].Type != OpDeleteMark {
			t.Fatalf("coalesce=%+v", got)
		}
	})
	t.Run("purge then mark stays purge", func(t *testing.T) {
		got := CoalesceOps([]*Op{op(1, OpDeletePurge, 4, 1), op(2, OpDeleteMark, 4, 1)})
		if len(got) != 1 || got[0].Type != OpDeletePurge || got[0].Key.Seq != 1 {
			t.Fatalf("coalesce=%+v want Purge@1 (later mark no-op on absent)", got)
		}
	})
	t.Run("mixed rids sorted by representative seq", func(t *testing.T) {
		ops := []*Op{
			op(5, OpDeleteMark, 9, 1),
			op(1, OpInsert, 1, 1, []byte("x")),
			op(3, OpDeletePurge, 2, 1),
			op(2, OpDeleteMark, 1, 1),
		}
		got := CoalesceOps(ops)
		// key1 chain is Insert@1 then Mark@2: both must survive so an initially
		// absent page still ends with a delete-marked record.
		if len(got) != 4 {
			t.Fatalf("len=%d want 4: %+v", len(got), got)
		}
		if got[0].RID.Key != 1 || got[0].Type != OpInsert || got[0].Key.Seq != 1 || string(got[0].Payload) != "x" {
			t.Fatalf("first reduced=%+v want insert key1@1 payload x", got[0])
		}
		if got[1].RID.Key != 1 || got[1].Type != OpDeleteMark || got[1].Key.Seq != 2 {
			t.Fatalf("second reduced=%+v want mark key1@2", got[1])
		}
		if got[2].RID.Key != 2 || got[2].Type != OpDeletePurge {
			t.Fatalf("third reduced=%+v want purge key2@3", got[2])
		}
		if got[3].RID.Key != 9 || got[3].Type != OpDeleteMark {
			t.Fatalf("fourth reduced=%+v want mark key9@5", got[3])
		}
	})
	t.Run("insert then mark on absent-start stays equivalent", func(t *testing.T) {
		chain := []*Op{op(1, OpInsert, 7, 1, []byte("p")), op(2, OpDeleteMark, 7, 1)}
		reduced := CoalesceOps(chain)
		if len(reduced) != 2 || reduced[0].Type != OpInsert || reduced[1].Type != OpDeleteMark {
			t.Fatalf("reduced=%+v want Insert then Mark", reduced)
		}
		// Applying the reduced stream to an empty tree must yield a deleted
		// record, exactly like the raw chain.
		raw := NewTree(IndexSpec{SpaceID: 1}, 256, 0)
		red := NewTree(IndexSpec{SpaceID: 1}, 256, 0)
		for _, o := range chain {
			if err := raw.ApplyOp(o); err != nil {
				t.Fatal(err)
			}
		}
		for _, o := range reduced {
			if err := red.ApplyOp(o); err != nil {
				t.Fatal(err)
			}
		}
		if !recordsEqual(raw.AllRecords(), red.AllRecords()) {
			t.Fatalf("insert+mark reduction not equivalent on empty start:\nraw=%v\nred=%v", raw.AllRecords(), red.AllRecords())
		}
	})
}

// TestCoalesceEquivalentToRawApplication builds two identical physical trees
// from the same base state, applies a random batch raw to one and the
// coalesced reduction to the other, and requires identical logical snapshots.
func TestCoalesceEquivalentToRawApplication(t *testing.T) {
	rng := rand.New(rand.NewSource(20261204))
	spec := IndexSpec{SpaceID: 99}
	for seed := 0; seed < 40; seed++ {
		raw := NewTree(spec, 256, 0)
		red := NewTree(spec, 256, 0)

		// Establish identical base state with random lifecycle ops.
		baseOps := randomOpBatch(rng, 60, 80)
		for _, o := range baseOps {
			_ = raw.ApplyOp(withSeq(o, 1))
			_ = red.ApplyOp(withSeq(o, 1))
		}

		batch := randomOpBatch(rng, 40, 120)
		for i, o := range batch {
			o.Key.Seq = SeqNo(i + 1)
			o.Key.Space = 99
			_ = raw.ApplyOp(o)
		}
		for _, o := range CoalesceOps(batch) {
			_ = red.ApplyOp(o)
		}

		a := raw.AllRecords()
		b := red.AllRecords()
		if !recordsEqual(a, b) {
			t.Fatalf("seed %d: coalesced snapshot differs from raw\nraw=%v\nred=%v", seed, a, b)
		}
	}
}

func withSeq(o *Op, seq SeqNo) *Op {
	cp := *o
	cp.Key.Seq = seq
	return &cp
}

func randomOpBatch(rng *rand.Rand, keyCount, n int) []*Op {
	ops := make([]*Op, 0, n)
	for i := 0; i < n; i++ {
		key := int64(rng.Intn(keyCount))
		pk := int64(rng.Intn(3))
		typ := OpType(1 + rng.Intn(3))
		var payload []byte
		if typ == OpInsert {
			payload = make([]byte, rng.Intn(24))
			_, _ = rng.Read(payload)
		}
		ops = append(ops, op(SeqNo(i+1), typ, key, pk, payload))
	}
	return ops
}

func recordsEqual(a, b []Record) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i].RID != b[i].RID || a[i].State != b[i].State || !reflect.DeepEqual(a[i].Payload, b[i].Payload) {
			return false
		}
	}
	return true
}
