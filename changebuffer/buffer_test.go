package changebuffer

import (
	"math/rand"
	"testing"
)

func TestOpTreeOrderedExtraction(t *testing.T) {
	tree := newOpTree()
	// Insert out of commit order across two pages and spaces.
	keys := []OpKey{
		{Space: 1, Page: 2, Seq: 30},
		{Space: 1, Page: 1, Seq: 10},
		{Space: 1, Page: 1, Seq: 20},
		{Space: 0, Page: 9, Seq: 1},
		{Space: 1, Page: 2, Seq: 5},
	}
	for _, k := range keys {
		tree.insert(&Op{Key: k, Type: OpInsert, RID: RID{Key: int64(k.Seq)}})
	}
	if tree.size != len(keys) {
		t.Fatalf("size=%d want %d", tree.size, len(keys))
	}

	all := tree.all()
	for i := 1; i < len(all); i++ {
		if all[i-1].Key.Compare(all[i].Key) >= 0 {
			t.Fatalf("all() not sorted at %d: %+v after %+v", i, all[i].Key, all[i-1].Key)
		}
	}

	// Range extract for page (Space=1,Page=1) must return Seq 10,20 only.
	var got []*Op
	tree.collectRange(OpKey{Space: 1, Page: 1, Seq: 0},
		OpKey{Space: 1, Page: 1, Seq: ^SeqNo(0)}, &got)
	if len(got) != 2 || got[0].Key.Seq != 10 || got[1].Key.Seq != 20 {
		t.Fatalf("page range wrong: %+v", got)
	}

	if !tree.delete(OpKey{Space: 1, Page: 1, Seq: 10}) {
		t.Fatal("delete returned false for existing key")
	}
	if tree.delete(OpKey{Space: 1, Page: 1, Seq: 10}) {
		t.Fatal("second delete should fail")
	}
	if tree.size != len(keys)-1 {
		t.Fatalf("size after delete=%d", tree.size)
	}
}

func TestChangeBufferPageGroupsAndExtract(t *testing.T) {
	b := NewChangeBuffer()
	mk := func(space SpaceID, page PageID, seq SeqNo, typ OpType, size int) *Op {
		return &Op{Key: OpKey{Space: space, Page: page, Seq: seq}, Type: typ, Size: size,
			RID: RID{Key: int64(seq)}}
	}
	b.Add(mk(1, 10, 1, OpInsert, 100))
	b.Add(mk(1, 10, 2, OpDeleteMark, 0))
	b.Add(mk(1, 10, 3, OpInsert, 40))
	b.Add(mk(1, 11, 4, OpInsert, 70))
	b.Add(mk(2, 10, 5, OpInsert, 10))

	if b.Len() != 5 || b.PageCount() != 3 {
		t.Fatalf("counts len=%d pages=%d", b.Len(), b.PageCount())
	}
	if got := b.PendingCost(PageKey{1, 10}); got != 140 {
		t.Fatalf("pending cost page10=%d want 140", got)
	}
	if b.PendingCost(PageKey{1, 11}) != 70 {
		t.Fatal("pending cost page11 wrong")
	}
	pages := b.Pages()
	wantPages := []PageKey{{1, 10}, {1, 11}, {2, 10}}
	for i, pk := range wantPages {
		if pages[i] != pk {
			t.Fatalf("pages[%d]=%+v want %+v", i, pages[i], pk)
		}
	}

	ops := b.ExtractPage(PageKey{Space: 1, Page: 10})
	if len(ops) != 3 {
		t.Fatalf("extract len=%d want 3", len(ops))
	}
	for i := 1; i < len(ops); i++ {
		if ops[i-1].Key.Seq >= ops[i].Key.Seq {
			t.Fatal("extracted batch not SeqNo ordered")
		}
	}
	if b.Len() != 2 || b.PageCount() != 2 || b.HasPage(PageKey{1, 10}) {
		t.Fatalf("after extract: len=%d pages=%d has=%v", b.Len(), b.PageCount(), b.HasPage(PageKey{1, 10}))
	}
	if b.ExtractPage(PageKey{1, 10}) != nil {
		t.Fatal("re-extracting empty page must return nil")
	}

	all := b.All()
	if len(all) != 2 || all[0].Key != (OpKey{1, 11, 4}) || all[1].Key != (OpKey{2, 10, 5}) {
		t.Fatalf("remaining all order wrong: %+v", all)
	}
}

func TestAVLStaysBalancedUnderRandomInsert(t *testing.T) {
	rng := rand.New(rand.NewSource(42))
	tree := newOpTree()
	const n = 5000
	keys := rng.Perm(n)
	for i, v := range keys {
		tree.insert(&Op{Key: OpKey{Space: 1, Page: 1, Seq: SeqNo(v + 1)}, Type: OpInsert})
		_ = i
	}
	if tree.size != n {
		t.Fatalf("size=%d want %d", tree.size, n)
	}
	// AVL height for 5000 nodes must be logarithmic (< 20).
	if h := tree.height(); h > 20 {
		t.Fatalf("AVL height=%d too large (unbalanced)", h)
	}
	all := tree.all()
	if len(all) != n {
		t.Fatalf("all len=%d", len(all))
	}
	for i := 1; i < len(all); i++ {
		if all[i-1].Key.Compare(all[i].Key) >= 0 {
			t.Fatalf("order broken at %d", i)
		}
	}
}
