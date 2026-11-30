package memmount

import (
	"errors"
	"testing"
)

func TestPropagationDomainInheritance(t *testing.T) {
	w := NewWorld()
	mustApply(t, w, Op{Kind: OpMount, Path: "mnt", Node: Node{
		Kind: KindRegular, Object: "objRoot", Range: Range{0, 1},
		Mask: MaskRead, Propagation: PropPrivate,
	}})
	// A child without an explicit attribute inherits the nearest ancestor's.
	mustApply(t, w, Op{Kind: OpMount, Path: "mnt/child", Node: Node{
		Kind: KindRegular, Object: "objChild", Range: Range{0, 1},
		Mask: MaskRead,
	}})
	child, _ := w.Lookup("mnt/child")
	if child.Propagation != PropPrivate {
		t.Fatalf("expected inherited private propagation, got %s", child.Propagation)
	}
	if root := w.DomainRoot("mnt/child"); root != "mnt" {
		t.Fatalf("expected domain root mnt, got %q", root)
	}

	// Marking the child slave breaks it out as its own (non-private) domain.
	mustApply(t, w, Op{Kind: OpSetProp, Path: "mnt/child", Prop: PropSlave})
	changed, _ := w.Lookup("mnt/child")
	if changed.Propagation != PropSlave {
		t.Fatalf("expected slave, got %s", changed.Propagation)
	}
	if root := w.DomainRoot("mnt/child"); root != "mnt" {
		t.Fatalf("slave node still resolves to nearest private ancestor, got %q", root)
	}
}

func TestSymlinkResolutionAndLoop(t *testing.T) {
	w := NewWorld()
	mustApply(t, w, Op{Kind: OpMount, Path: "a/target", Node: regNode("objA", 0, 10, MaskRead)})
	mustApply(t, w, Op{Kind: OpSymlink, Path: "a/link", Node: Node{
		Kind: KindSymlink, SymlinkTo: "target", Propagation: PropShared,
	}})
	mustApply(t, w, Op{Kind: OpSymlink, Path: "a/up", Node: Node{
		Kind: KindSymlink, SymlinkTo: "../a/target", Propagation: PropShared,
	}})

	for _, p := range []string{"a/link", "a/up"} {
		resolved, node, err := w.Resolve(p, ResolveOptions{})
		if err != nil {
			t.Fatalf("resolve %s: %v", p, err)
		}
		if resolved != "a/target" || node.Object != "objA" {
			t.Fatalf("unexpected resolution %s -> %s (%s)", p, resolved, node.Object)
		}
	}

	// A link that resolves inside the view but outside the declared
	// resolution boundary is rejected at resolve time.
	mustApply(t, w, Op{Kind: OpSymlink, Path: "a/out", Node: Node{
		Kind: KindSymlink, SymlinkTo: "../b/elsewhere", Propagation: PropShared,
	}})
	mustApply(t, w, Op{Kind: OpMount, Path: "b/elsewhere", Node: regNode("objB", 0, 1, MaskRead)})
	if _, _, err := w.Resolve("a/out", ResolveOptions{Boundary: "a"}); !errors.Is(err, ErrBoundaryEscape) {
		t.Fatalf("expected boundary escape, got %v", err)
	}
	// Without the boundary constraint, the same link resolves normally.
	if _, n, err := w.Resolve("a/out", ResolveOptions{}); err != nil || n.Object != "objB" {
		t.Fatalf("unconstrained resolution failed: %v %+v", err, n)
	}

	// A self loop trips the link cap.
	mustApply(t, w, Op{Kind: OpSymlink, Path: "a/loop", Node: Node{
		Kind: KindSymlink, SymlinkTo: "loop", Propagation: PropShared,
	}})
	if _, _, err := w.Resolve("a/loop", ResolveOptions{}); !errors.Is(err, ErrSymlinkLoop) {
		t.Fatalf("expected symlink loop, got %v", err)
	}
}

func TestHardlinkSharesObjectNotAliasState(t *testing.T) {
	w := NewWorld()
	mustApply(t, w, Op{Kind: OpMount, Path: "a/src", Node: regNode("objA", 0, 100, MaskRead)})
	mustApply(t, w, Op{Kind: OpHardlink, Path: "a/ln", Target: "a/src",
		Node: Node{Propagation: PropShared}})

	src, _ := w.Lookup("a/src")
	ln, _ := w.Lookup("a/ln")
	if src.Object != ln.Object {
		t.Fatalf("hardlink must share immutable object ID")
	}

	// Re-slicing one alias changes only that binding; the object ID stays.
	mustApply(t, w, Op{Kind: OpReslice, Path: "a/ln", NewRange: Range{Offset: 10, Len: 20}})
	ln2, _ := w.Lookup("a/ln")
	src2, _ := w.Lookup("a/src")
	if ln2.Range != (Range{10, 20}) || src2.Range != (Range{0, 100}) {
		t.Fatalf("reslice must stay local to one alias: %+v vs %+v", ln2.Range, src2.Range)
	}
	if ln2.Object != src2.Object {
		t.Fatalf("object identity must survive reslicing")
	}
}

func TestCheckpointMissingAndPartial(t *testing.T) {
	w := NewWorld()
	mustApply(t, w, Op{Kind: OpMount, Path: "a/keep", Node: regNode("objA", 0, 1, MaskRead)})
	cp := memmountCheckpointMissing()
	if !cp.Matches(w) {
		t.Fatalf("checkpoint with missing attestation should match")
	}
	mustApply(t, w, Op{Kind: OpMount, Path: "a/gone", Node: regNode("objB", 0, 1, MaskRead)})
	if cp.Matches(w) {
		t.Fatalf("checkpoint must fail once a missing-attested path is bound")
	}
}

func memmountCheckpointMissing() Checkpoint {
	return Checkpoint{Entries: []Attested{
		{Path: "a/keep", Node: regNode("objA", 0, 1, MaskRead)},
		{Path: "a/gone", Missing: true},
	}}
}
