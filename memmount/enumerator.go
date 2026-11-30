package memmount

import (
	"sort"
)

// History is one full gap completion (or complete log reconstruction): the
// resulting world and the primitive sequence that produced it.
type History struct {
	World *World
	Ops   []Op
}

// EnumerateGap enumerates every world reachable from start within the gap's
// signed operation window that is compatible with the exit checkpoint.
//
// The universe bounds the finite set of names, objects, sub-ranges, masks,
// propagation values, link targets and boundaries an attacker can use. The
// branch cap protects callers from exponential blow-up on larger logs; when
// reached the function returns ErrEnumerationCap together with the partial
// frontier.
func EnumerateGap(start *World, gap Gap, uni Universe, branchCap int) ([]History, error) {
	if !gap.Entry.Matches(start) {
		return nil, ErrInvalidOp
	}
	maxOps := gap.MaxOps
	if maxOps <= 0 {
		maxOps = defaultMaxGapOps
	}
	type frontier struct {
		world *World
		ops   []Op
	}
	current := []frontier{{world: start.Clone(), ops: nil}}
	seen := map[string]struct{}{start.CanonicalKey(): {}}
	var compatible []History

	if gap.Exit.Matches(start) {
		compatible = append(compatible, History{World: start.Clone(), Ops: nil})
	}
	for depth := 0; depth < maxOps; depth++ {
		var next []frontier
		for _, item := range current {
			candidates := candidateOps(item.world, gap, uni)
			for _, op := range candidates {
				w2 := item.world.Clone()
				if err := w2.Apply(op); err != nil {
					continue
				}
				key := w2.CanonicalKey()
				if _, ok := seen[key]; ok {
					continue
				}
				seen[key] = struct{}{}
				ops2 := append(append([]Op(nil), item.ops...), op)
				next = append(next, frontier{world: w2, ops: ops2})
				if gap.Exit.Matches(w2) {
					compatible = append(compatible, History{World: w2.Clone(), Ops: ops2})
				}
				if branchCap > 0 && len(seen) > branchCap {
					return compatible, ErrEnumerationCap
				}
			}
		}
		current = next
	}
	sort.SliceStable(compatible, func(i, j int) bool {
		return compatible[i].World.CanonicalKey() < compatible[j].World.CanonicalKey()
	})
	return compatible, nil
}

// candidateOps builds every universe-bounded primitive the gap permits.
// Precondition failures are filtered later by World.Apply, keeping the
// generator purely structural.
func candidateOps(w *World, gap Gap, uni Universe) []Op {
	var ops []Op
	boundaries := append([]string{""}, uni.Boundaries...)
	scopedNames := make([]string, 0, len(uni.Names))
	for _, n := range uni.Names {
		if gap.inScope(n) {
			scopedNames = append(scopedNames, n)
		}
	}
	scopedTargets := make([]string, 0, len(uni.LinkTargets))
	for _, t := range uni.LinkTargets {
		if c, err := cleanRel(t); err == nil && gap.inScope(c) {
			scopedTargets = append(scopedTargets, t)
		}
	}

	if gap.allows(OpMount) {
		for _, p := range scopedNames {
			for _, obj := range uni.Objects {
				for _, r := range uni.Ranges {
					for _, m := range uni.Masks {
						for _, prop := range uni.Propagations {
							ops = append(ops, Op{
								Kind: OpMount,
								Path: p,
								Node: Node{
									Kind:        KindRegular,
									Object:      obj,
									Range:       r,
									Mask:        m,
									Propagation: prop,
								},
							})
						}
					}
				}
			}
		}
	}
	if gap.allows(OpRemove) {
		for _, p := range scopedNames {
			ops = append(ops, Op{Kind: OpRemove, Path: p})
		}
	}
	if gap.allows(OpMove) {
		for _, from := range scopedNames {
			for _, dst := range scopedNames {
				if from == dst {
					continue
				}
				for _, b := range boundaries {
					ops = append(ops, Op{Kind: OpMove, From: from, Path: dst, Boundary: b})
				}
			}
		}
	}
	if gap.allows(OpSymlink) {
		for _, p := range scopedNames {
			for _, target := range scopedTargets {
				for _, b := range boundaries {
					ops = append(ops, Op{
						Kind:     OpSymlink,
						Path:     p,
						Boundary: b,
						Node: Node{
							Kind:        KindSymlink,
							SymlinkTo:   target,
							Propagation: PropShared,
						},
					})
				}
			}
		}
	}

	if gap.allows(OpHardlink) {
		for _, dst := range scopedNames {
			for _, target := range scopedNames {
				if dst == target {
					continue
				}
				for _, b := range boundaries {
					ops = append(ops, Op{
						Kind:     OpHardlink,
						Path:     dst,
						Target:   target,
						Boundary: b,
						Node:     Node{Propagation: PropShared},
					})
				}
			}
		}
	}
	if gap.allows(OpReslice) {
		for _, p := range scopedNames {
			for _, r := range uni.Ranges {
				ops = append(ops, Op{Kind: OpReslice, Path: p, NewRange: r})
			}
		}
	}
	if gap.allows(OpChmod) {
		for _, p := range scopedNames {
			for _, m := range uni.Masks {
				ops = append(ops, Op{Kind: OpChmod, Path: p, Mask: m})
			}
		}
	}
	if gap.allows(OpSetProp) {
		for _, p := range scopedNames {
			for _, prop := range uni.Propagations {
				ops = append(ops, Op{Kind: OpSetProp, Path: p, Prop: prop})
			}
		}
	}
	return dedupeOps(ops)
}

func dedupeOps(in []Op) []Op {
	seen := map[string]struct{}{}
	out := in[:0]
	for _, op := range in {
		key := opKey(op)
		if _, ok := seen[key]; ok {
			continue
		}
		seen[key] = struct{}{}
		out = append(out, op)
	}
	return out
}

func opKey(op Op) string {
	return string(op.Kind) + "|" + op.Path + "|" + op.From + "|" + op.Target + "|" +
		op.Boundary + "|" + nodeKey(op.Node) + "|" +
		itoa(uint64(op.NewRange.Offset)) + ":" + itoa(op.NewRange.Len) + "|" +
		itoa(uint64(op.Mask)) + "|" + itoa(uint64(op.Prop))
}

func itoa(v uint64) string {
	if v == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for v > 0 {
		i--
		buf[i] = byte('0' + v%10)
		v /= 10
	}
	return string(buf[i:])
}

// Reconstruct enumerates every complete world consistent with the whole log,
// threading each gap's possible worlds into the following concrete steps and
// subsequent gaps. It is the reference implementation for short logs.
func Reconstruct(initial *World, log Log, uni Universe, branchCap int) ([]History, error) {
	frontier := []History{{World: initial.Clone(), Ops: nil}}
	for _, step := range log.Steps {
		var next []History
		for _, h := range frontier {
			if step.Op != nil {
				w2 := h.World.Clone()
				if err := w2.Apply(*step.Op); err != nil {
					return nil, err
				}
				next = append(next, History{
					World: w2,
					Ops:   append(append([]Op(nil), h.Ops...), *step.Op),
				})
				continue
			}
			gapWorlds, err := EnumerateGap(h.World, *step.Gap, uni, branchCap)
			if err != nil && err != ErrEnumerationCap {
				return nil, err
			}
			for _, gw := range gapWorlds {
				next = append(next, History{
					World: gw.World,
					Ops:   append(append([]Op(nil), h.Ops...), gw.Ops...),
				})
			}
		}
		frontier = dedupeHistories(next)
		if branchCap > 0 && len(frontier) > branchCap {
			return frontier, ErrEnumerationCap
		}
	}
	sort.SliceStable(frontier, func(i, j int) bool {
		return frontier[i].World.CanonicalKey() < frontier[j].World.CanonicalKey()
	})
	return frontier, nil
}

func dedupeHistories(in []History) []History {
	seen := map[string]struct{}{}
	out := in[:0]
	for _, h := range in {
		key := h.World.CanonicalKey()
		if _, ok := seen[key]; ok {
			continue
		}
		seen[key] = struct{}{}
		out = append(out, h)
	}
	return out
}
