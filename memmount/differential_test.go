package memmount

import (
	"math/rand"
	"testing"
)

// TestDifferentialAbstractVsEnumeration cross-checks the three-valued
// abstract engine against the full-enumeration reference semantics on many
// randomly generated short logs. The abstract engine is sound when it never
// reports Recoverable while the reference sees divergent histories.
func TestDifferentialAbstractVsEnumeration(t *testing.T) {
	const scenarios = 80
	policy := baselinePolicy()
	eng := &Engine{MaxGapOps: 1}

	for seed := int64(1); seed <= scenarios; seed++ {
		rng := rand.New(rand.NewSource(seed))
		initial, log, queries, extraNames := randomScenario(rng)
		uni := BuildUniverse(initial, log, extraNames...)
		// The universe must contain every value the gap primitives can
		// assign; otherwise enumeration would silently miss divergent
		// histories the abstract engine correctly flags.
		uni = completeUniverse(uni)

		for _, q := range queries {
			abstract := eng.Analyze(initial, log, q, policy)
			reference := eng.AnalyzeReference(initial, log, uni, q, policy)
			if reference.Reason != nil && reference.Reason == ErrEnumerationCap {
				continue
			}
			if abstract.Verdict != reference.Verdict {
				t.Fatalf("seed %d query %q verdict mismatch: abstract=%s reference=%s",
					seed, q.Path, abstract.Verdict, reference.Verdict)
			}
			if abstract.Verdict == VerdictRecoverable {
				if abstract.Object != reference.Object ||
					abstract.Range != reference.Range ||
					abstract.Mask != reference.Mask ||
					abstract.Resolved != reference.Resolved {
					t.Fatalf("seed %d query %q binding mismatch: %+v vs %+v",
						seed, q.Path, abstract, reference)
				}
			}
		}
	}
}

func completeUniverse(u Universe) Universe {
	haveProp := map[Propagation]bool{}
	for _, p := range u.Propagations {
		haveProp[p] = true
	}
	for _, p := range []Propagation{PropShared, PropSlave, PropPrivate} {
		if !haveProp[p] {
			u.Propagations = append(u.Propagations, p)
		}
	}
	haveMask := map[Mask]bool{}
	for _, m := range u.Masks {
		haveMask[m] = true
	}
	for _, m := range []Mask{0, MaskRead, MaskWrite, MaskExecute,
		MaskRead | MaskWrite, MaskRead | MaskExecute, MaskWrite | MaskExecute,
		MaskRead | MaskWrite | MaskExecute} {
		if !haveMask[m] {
			u.Masks = append(u.Masks, m)
		}
	}
	if len(u.Ranges) == 0 {
		u.Ranges = []Range{{0, 1}}
	}
	if len(u.Objects) == 0 {
		u.Objects = []ObjectID{"objA"}
	}
	return u
}

// TestDifferentialConcreteLogs exercises the common no-gap path where every
// operation is signed and concrete.
func TestDifferentialConcreteLogs(t *testing.T) {
	policy := baselinePolicy()
	eng := &Engine{MaxGapOps: 1}
	for seed := int64(200); seed < 260; seed++ {
		rng := rand.New(rand.NewSource(seed))
		initial, log, queries := randomConcreteScenario(rng)
		uni := BuildUniverse(initial, log)
		for _, q := range queries {
			abstract := eng.Analyze(initial, log, q, policy)
			reference := eng.AnalyzeReference(initial, log, uni, q, policy)
			if abstract.Verdict != reference.Verdict {
				t.Fatalf("seed %d query %q concrete mismatch: %s vs %s",
					seed, q.Path, abstract.Verdict, reference.Verdict)
			}
		}
	}
}

var diffPaths = []string{"a/secret", "a/mirror", "b/public", "c/other"}
var diffObjects = []ObjectID{"objA", "objB", "objC"}
var diffRanges = []Range{{0, 64}, {0, 128}, {8, 32}}
var diffMasks = []Mask{MaskRead, MaskRead | MaskWrite}

func randomScenario(rng *rand.Rand) (*World, Log, []Query, []string) {
	w := NewWorld()
	for i, p := range diffPaths {
		node := Node{
			Kind:        KindRegular,
			Object:      diffObjects[i%len(diffObjects)],
			Range:       diffRanges[i%len(diffRanges)],
			Mask:        diffMasks[i%len(diffMasks)],
			Propagation: PropShared,
		}
		_ = w.Apply(Op{Kind: OpMount, Path: p, Node: node})
	}

	var log Log
	allowed := []OpKind{OpMount, OpRemove, OpChmod, OpReslice, OpHardlink, OpSetProp}
	gaps := 1 + rng.Intn(2)
	// Disjoint scopes keep multiple gaps causally independent: each gap's
	// entry attestations then hold across every completion of the others,
	// exactly the property the side-branch tests rely on. A single gap may
	// still be view-global.
	scopePool := []string{"a", "b", "c"}
	rng.Shuffle(len(scopePool), func(i, j int) {
		scopePool[i], scopePool[j] = scopePool[j], scopePool[i]
	})
	for g := 0; g < gaps; g++ {
		scopeRoot := scopePool[g]
		if gaps == 1 && rng.Intn(2) == 0 {
			scopeRoot = ""
		}
		opSet := pickOps(rng, allowed)
		var entries []Attested
		for _, p := range diffPaths {
			if scopeRoot != "" && !within(scopeRoot, p) {
				continue
			}
			if rng.Intn(2) == 0 {
				if n, ok := w.Lookup(p); ok {
					entries = append(entries, Attested{Path: p, Node: n})
				}
			}
		}
		var exit []Attested
		for _, e := range entries {
			if rng.Intn(2) == 0 {
				exit = append(exit, e)
			}
		}
		log.AppendGap(Gap{
			AllowedOps: opSet,
			Scope:      scopeRoot,
			Entry:      Checkpoint{Entries: entries},
			Exit:       Checkpoint{Entries: exit},
			MaxOps:     1,
		})
	}

	queries := make([]Query, 0, len(diffPaths))
	for _, p := range diffPaths {
		queries = append(queries, Query{Path: p})
	}
	extraNames := []string{"a/secret", "a/mirror", "b/public", "c/other", "a/new"}
	return w, log, queries, extraNames
}

func pickOps(rng *rand.Rand, pool []OpKind) []OpKind {
	n := 1 + rng.Intn(3)
	perm := rng.Perm(len(pool))
	out := make([]OpKind, 0, n)
	for i := 0; i < n; i++ {
		out = append(out, pool[perm[i]])
	}
	return out
}

func randomConcreteScenario(rng *rand.Rand) (*World, Log, []Query) {
	w := NewWorld()
	for i, p := range diffPaths {
		node := Node{
			Kind:        KindRegular,
			Object:      diffObjects[i%len(diffObjects)],
			Range:       diffRanges[i%len(diffRanges)],
			Mask:        diffMasks[i%len(diffMasks)],
			Propagation: PropShared,
		}
		_ = w.Apply(Op{Kind: OpMount, Path: p, Node: node})
	}
	var log Log
	steps := rng.Intn(4)
	for i := 0; i < steps; i++ {
		p := diffPaths[rng.Intn(len(diffPaths))]
		switch rng.Intn(3) {
		case 0:
			log.AppendOp(Op{Kind: OpChmod, Path: p, Mask: diffMasks[rng.Intn(len(diffMasks))]})
		case 1:
			log.AppendOp(Op{Kind: OpReslice, Path: p, NewRange: diffRanges[rng.Intn(len(diffRanges))]})
		case 2:
			log.AppendOp(Op{
				Kind: OpSetProp,
				Path: p,
				Prop: []Propagation{PropShared, PropSlave, PropPrivate}[rng.Intn(3)],
			})
		}
	}
	queries := make([]Query, 0, len(diffPaths))
	for _, p := range diffPaths {
		queries = append(queries, Query{Path: p})
	}
	return w, log, queries
}
