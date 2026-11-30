package memmount

import "testing"

func TestWorldEqualityAndLen(t *testing.T) {
	w1 := NewWorld()
	mustApply(t, w1, Op{Kind: OpMount, Path: "a", Node: regNode("objA", 0, 1, MaskRead)})
	w2 := w1.Clone()
	if !w1.Equal(w2) || w1.Len() != 1 {
		t.Fatalf("cloned worlds must be equal with one node")
	}
	mustApply(t, w2, Op{Kind: OpRemove, Path: "a"})
	if w1.Equal(w2) || w2.Len() != 0 {
		t.Fatalf("remove must break equality and empty the clone")
	}
}

func TestMaskContains(t *testing.T) {
	m := MaskRead | MaskWrite
	if !m.Contains(MaskRead) || m.Contains(MaskExecute) {
		t.Fatalf("unexpected mask containment")
	}
	if (MaskRead).Contains(MaskWrite) {
		t.Fatalf("read must not contain write")
	}
}

func TestAbstractRemoveMarksAbsent(t *testing.T) {
	w := NewWorld()
	mustApply(t, w, Op{Kind: OpMount, Path: "a", Node: regNode("objA", 0, 1, MaskRead)})
	abs := NewAbstractState(w)
	if err := abs.ApplyConcrete(w, Op{Kind: OpRemove, Path: "a"}); err != nil {
		t.Fatal(err)
	}
	cell := abs.cells["a"]
	if !cell.absent || cell.status != cellConcrete {
		t.Fatalf("expected concrete absent cell, got %+v", cell)
	}
}
