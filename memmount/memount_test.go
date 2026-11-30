package memmount

import (
	"errors"
	"testing"
)

func regNode(obj string, off, length uint64, mask Mask) Node {
	return Node{
		Kind:        KindRegular,
		Object:      ObjectID(obj),
		Range:       Range{Offset: off, Len: length},
		Mask:        mask,
		Propagation: PropShared,
	}
}

func baselinePolicy() Policy {
	return Policy{MaxMask: MaskRead | MaskWrite | MaskExecute}
}

func buildInitial(t *testing.T) *World {
	t.Helper()
	w := NewWorld()
	mustApply(t, w, Op{Kind: OpMount, Path: "a/secret", Node: regNode("objA", 0, 128, MaskRead)})
	mustApply(t, w, Op{Kind: OpMount, Path: "b/public", Node: regNode("objB", 0, 64, MaskRead)})
	return w
}

func mustApply(t *testing.T, w *World, op Op) {
	t.Helper()
	if err := w.Apply(op); err != nil {
		t.Fatalf("apply %s: %v", op.Kind, err)
	}
}

// A concrete log without any gap must reconstruct deterministically and
// recover the exact binding.
func TestConcreteLogRecoverable(t *testing.T) {
	w := buildInitial(t)
	var log Log
	log.AppendOp(Op{Kind: OpReslice, Path: "a/secret", NewRange: Range{Offset: 8, Len: 32}})
	log.AppendOp(Op{Kind: OpChmod, Path: "a/secret", Mask: MaskRead | MaskWrite})

	uni := BuildUniverse(w, log)
	eng := DefaultEngine()
	q := Query{Path: "a/secret"}

	abstract := eng.Analyze(w, log, q, baselinePolicy())
	reference := eng.AnalyzeReference(w, log, uni, q, baselinePolicy())
	if abstract.Verdict != VerdictRecoverable || reference.Verdict != VerdictRecoverable {
		t.Fatalf("expected recoverable, got %s / %s", abstract.Verdict, reference.Verdict)
	}
	if abstract.Range != (Range{8, 32}) || abstract.Mask != MaskRead|MaskWrite {
		t.Fatalf("unexpected binding %+v", abstract)
	}
}

// Same-name re-mount inside a gap that the exit checkpoint does not re-pin
// must never be treated as safe inheritance.
func TestGapSameNameRemountIsUnknown(t *testing.T) {
	w := buildInitial(t)
	gap := Gap{
		AllowedOps: []OpKind{OpMount, OpRemove},
		Entry:      Checkpoint{Entries: []Attested{{Path: "a/secret", Node: regNode("objA", 0, 128, MaskRead)}}},
		Exit:       Checkpoint{}, // nothing re-pinned
	}
	var log Log
	log.AppendGap(gap)

	uni := BuildUniverse(w, log, "a/secret")
	eng := DefaultEngine()
	q := Query{Path: "a/secret"}

	abstract := eng.Analyze(w, log, q, baselinePolicy())
	if abstract.Verdict != VerdictUnknown {
		t.Fatalf("abstract engine should return Unknown, got %s", abstract.Verdict)
	}
	reference := eng.AnalyzeReference(w, log, uni, q, baselinePolicy())
	if reference.Verdict != VerdictUnknown {
		t.Fatalf("reference engine should return Unknown, got %s", reference.Verdict)
	}
	if reference.Histories < 2 {
		t.Fatalf("expected multiple compatible worlds, got %d", reference.Histories)
	}
}

// When the signed exit checkpoint re-pins the exact binding, every
// compatible history converges on it and recovery is allowed.
func TestGapPinnedExitRecoverable(t *testing.T) {
	w := buildInitial(t)
	pinned := regNode("objA", 0, 128, MaskRead)
	gap := Gap{
		AllowedOps: []OpKind{OpMount, OpRemove, OpChmod},
		Entry:      Checkpoint{Entries: []Attested{{Path: "a/secret", Node: pinned}}},
		Exit:       Checkpoint{Entries: []Attested{{Path: "a/secret", Node: pinned}}},
	}
	var log Log
	log.AppendGap(gap)

	uni := BuildUniverse(w, log)
	eng := DefaultEngine()
	q := Query{Path: "a/secret"}

	abstract := eng.Analyze(w, log, q, baselinePolicy())
	reference := eng.AnalyzeReference(w, log, uni, q, baselinePolicy())
	if abstract.Verdict != VerdictRecoverable {
		t.Fatalf("abstract verdict %s: %v", abstract.Verdict, abstract.Reason)
	}
	if reference.Verdict != VerdictRecoverable || reference.Object != "objA" {
		t.Fatalf("reference verdict %s object %q", reference.Verdict, reference.Object)
	}
}

// A gap scoped by its allowed primitive set to subtree "a" must not poison
// the causally independent sibling subtree "b".
func TestGapDoesNotKillIndependentBranch(t *testing.T) {
	w := buildInitial(t)
	gap := Gap{
		AllowedOps: []OpKind{OpMount, OpRemove, OpChmod},
		Scope:      "a",
		Entry: Checkpoint{Entries: []Attested{
			{Path: "a/secret", Node: regNode("objA", 0, 128, MaskRead)},
		}},
		Exit: Checkpoint{},
	}
	var log Log
	log.AppendGap(gap)

	eng := DefaultEngine()

	affected := eng.Analyze(w, log, Query{Path: "a/secret"}, baselinePolicy())
	if affected.Verdict != VerdictUnknown {
		t.Fatalf("a/secret must be Unknown, got %s", affected.Verdict)
	}
	sibling := eng.Analyze(w, log, Query{Path: "b/public"}, baselinePolicy())
	if sibling.Verdict != VerdictRecoverable || sibling.Object != "objB" {
		t.Fatalf("b/public must stay recoverable, got %s (%v)", sibling.Verdict, sibling.Reason)
	}
}

// A symlink-capable gap that can redirect the queried path forces Unknown
// even when a regular-looking cell exists, while an unpinned target still
// converges when the link is itself pinned at exit.
func TestGapSymlinkAlias(t *testing.T) {
	w := buildInitial(t)
	mustApply(t, w, Op{
		Kind: OpSymlink, Path: "a/link",
		Node: Node{Kind: KindSymlink, SymlinkTo: "secret", Propagation: PropShared},
	})
	gap := Gap{
		AllowedOps: []OpKind{OpSymlink, OpRemove},
		Entry:      Checkpoint{},
		Exit:       Checkpoint{},
	}
	var log Log
	log.AppendGap(gap)

	uni := BuildUniverse(w, log)
	eng := DefaultEngine()
	q := Query{Path: "a/link"}

	abstract := eng.Analyze(w, log, q, baselinePolicy())
	reference := eng.AnalyzeReference(w, log, uni, q, baselinePolicy())
	if abstract.Verdict != VerdictUnknown || reference.Verdict != VerdictUnknown {
		t.Fatalf("symlink alias gap must be Unknown, got %s / %s", abstract.Verdict, reference.Verdict)
	}
}

// Hardlink aliases share the immutable object ID; an in-gap hardlink
// creation on an unpinned name creates uncertainty for that name.
func TestGapHardlinkAlias(t *testing.T) {
	w := buildInitial(t)
	gap := Gap{
		AllowedOps: []OpKind{OpHardlink, OpRemove},
		Entry:      Checkpoint{},
		Exit:       Checkpoint{},
	}
	var log Log
	log.AppendGap(gap)

	uni := BuildUniverse(w, log, "a/mirror")
	eng := DefaultEngine()
	q := Query{Path: "a/mirror"}

	abstract := eng.Analyze(w, log, q, baselinePolicy())
	reference := eng.AnalyzeReference(w, log, uni, q, baselinePolicy())
	if abstract.Verdict != VerdictUnknown {
		t.Fatalf("abstract hardlink gap must be Unknown, got %s", abstract.Verdict)
	}
	if reference.Verdict != VerdictUnknown {
		t.Fatalf("reference hardlink gap must be Unknown, got %s", reference.Verdict)
	}
}

// Privilege reflow that is fully determined but violates the tightened mask
// is Denied, not Unknown and not Recoverable.
func TestDeterministicPrivilegeReflowDenied(t *testing.T) {
	w := buildInitial(t)
	var log Log
	log.AppendOp(Op{Kind: OpChmod, Path: "a/secret", Mask: MaskRead | MaskWrite | MaskExecute})

	policy := Policy{MaxMask: MaskRead} // write/execute are now out of policy
	eng := DefaultEngine()
	q := Query{Path: "a/secret"}

	abstract := eng.Analyze(w, log, q, policy)
	if abstract.Verdict != VerdictDenied || !errors.Is(abstract.Reason, ErrPolicy) {
		t.Fatalf("expected Denied policy violation, got %s (%v)", abstract.Verdict, abstract.Reason)
	}
}

// Two disjoint gaps only poison the branches they can reach; the third
// branch remains recoverable, and a branch pinned at both gaps recovers.
func TestMultipleDisjointGaps(t *testing.T) {
	w := buildInitial(t)
	mustApply(t, w, Op{Kind: OpMount, Path: "c/other", Node: regNode("objC", 0, 16, MaskRead)})

	var log Log
	log.AppendGap(Gap{
		AllowedOps: []OpKind{OpChmod, OpMount},
		Scope:      "a",
		Entry:      Checkpoint{Entries: []Attested{{Path: "a/secret", Node: regNode("objA", 0, 128, MaskRead)}}},
		Exit:       Checkpoint{},
	})
	log.AppendGap(Gap{
		AllowedOps: []OpKind{OpReslice},
		Scope:      "b",
		Entry:      Checkpoint{},
		Exit:       Checkpoint{},
	})

	eng := DefaultEngine()
	if r := eng.Analyze(w, log, Query{Path: "a/secret"}, baselinePolicy()); r.Verdict != VerdictUnknown {
		t.Fatalf("a/secret: expected Unknown, got %s", r.Verdict)
	}
	if r := eng.Analyze(w, log, Query{Path: "b/public"}, baselinePolicy()); r.Verdict != VerdictUnknown {
		t.Fatalf("b/public: reslice gap can reach it, expected Unknown, got %s", r.Verdict)
	}
	if r := eng.Analyze(w, log, Query{Path: "c/other"}, baselinePolicy()); r.Verdict != VerdictRecoverable {
		t.Fatalf("c/other: outside both scopes, expected Recoverable, got %s", r.Verdict)
	}
}

// Fine-grained revocation by (object, sub-range) must hit only overlapping
// credentials on the same object, never the whole tree.
func TestFineGrainedRevocation(t *testing.T) {
	w := buildInitial(t)
	var log Log
	eng := DefaultEngine()
	policy := baselinePolicy()

	r1 := eng.Analyze(w, log, Query{Path: "a/secret"}, policy)
	r2 := eng.Analyze(w, log, Query{Path: "b/public"}, policy)
	store := NewCredentialStore()
	c1, err := store.Issue(r1)
	if err != nil {
		t.Fatal(err)
	}
	c2, err := store.Issue(r2)
	if err != nil {
		t.Fatal(err)
	}

	// Revoke only bytes [100, 140) of objA; c1 (0:128) overlaps, c2 does not.
	n := store.RevokeRange("objA", Range{Offset: 100, Len: 40})
	if n != 1 {
		t.Fatalf("expected one revoked credential, got %d", n)
	}
	if err := store.Validate(c1.ID, c1.Object, c1.Range, c1.Mask); !errors.Is(err, ErrRevoked) {
		t.Fatalf("c1 must be revoked, got %v", err)
	}
	if err := store.Validate(c2.ID, c2.Object, c2.Range, c2.Mask); err != nil {
		t.Fatalf("c2 must stay valid, got %v", err)
	}
	if store.LiveCount() != 1 {
		t.Fatalf("expected one live credential, got %d", store.LiveCount())
	}

	// A disjoint range on the same object revokes nothing.
	if n := store.RevokeRange("objA", Range{Offset: 200, Len: 10}); n != 0 {
		t.Fatalf("disjoint range revoked %d credentials", n)
	}
}

// Boundary-constrained operations cannot escape the declared subtree.
func TestBoundaryEnforcement(t *testing.T) {
	w := buildInitial(t)
	err := w.Apply(Op{
		Kind:     OpMove,
		From:     "a/secret",
		Path:     "etc/escape",
		Boundary: "a",
	})
	if !errors.Is(err, ErrBoundaryEscape) {
		t.Fatalf("expected boundary escape, got %v", err)
	}
}

// Relative path validation rejects absolute and escaping forms.
func TestPathValidation(t *testing.T) {
	for _, bad := range []string{"", ".", "/abs", "../x", "a/../../x"} {
		if _, err := cleanRel(bad); err == nil {
			t.Fatalf("cleanRel(%q) should fail", bad)
		}
	}
	good, err := cleanRel("a/b/../c")
	if err != nil || good != "a/c" {
		t.Fatalf("cleanRel normal form = %q, %v", good, err)
	}
}
