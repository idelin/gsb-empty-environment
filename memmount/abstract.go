package memmount

// cellStatus marks how precisely a path cell is known.
type cellStatus uint8

const (
	cellConcrete cellStatus = iota // identical node in every history
	cellVariant                    // at least two histories differ at this path
)

// abstractCell is a three-valued cell: concrete node, variant (one or more
// possible nodes / absence), or absent in every history.
type abstractCell struct {
	status cellStatus
	absent bool
	node   Node
}

// AbstractState over-approximates the set of worlds reachable at one log
// position. It keeps exact bindings for concrete cells and marks every cell
// that may differ between checkpoint-compatible histories as variant.
type AbstractState struct {
	cells map[string]abstractCell
}

// NewAbstractState builds an exact abstract view of a concrete world.
func NewAbstractState(w *World) *AbstractState {
	a := &AbstractState{cells: map[string]abstractCell{}}
	if w == nil {
		return a
	}
	for p, n := range w.nodes {
		a.cells[p] = abstractCell{status: cellConcrete, node: n}
	}
	return a
}

func (a *AbstractState) setConcrete(p string, n Node) {
	a.cells[p] = abstractCell{status: cellConcrete, node: n}
}

func (a *AbstractState) setAbsent(p string) {
	a.cells[p] = abstractCell{status: cellConcrete, absent: true}
}

func (a *AbstractState) setVariant(p string) {
	a.cells[p] = abstractCell{status: cellVariant}
}

// ApplyConcrete applies a signed concrete operation. A failed precondition
// on a concrete log makes the whole log invalid and is returned to the
// caller; an operation touching a variant cell cannot be concretely applied
// and propagates the uncertainty.
func (a *AbstractState) ApplyConcrete(w *World, op Op) error {
	if err := w.Apply(op); err != nil {
		return err
	}
	switch op.Kind {
	case OpMount:
		p, _ := cleanRel(op.Path)
		if a.anyVariantPrefix(p) {
			a.setVariant(p)
		} else {
			n, _ := w.Lookup(p)
			a.setConcrete(p, n)
		}
	case OpRemove:
		p, _ := cleanRel(op.Path)
		if a.variantAt(p) {
			a.setVariant(p)
		} else {
			a.setAbsent(p)
		}
	case OpMove:
		from, _ := cleanRel(op.From)
		dst, _ := cleanRel(op.Path)
		if a.variantAt(from) || a.anyVariantPrefix(from) || a.anyVariantPrefix(dst) {
			a.setVariant(from)
			a.setVariant(dst)
		} else {
			a.setAbsent(from)
			if n, ok := w.Lookup(dst); ok {
				a.setConcrete(dst, n)
			} else {
				a.setVariant(dst)
			}
		}
	case OpSymlink:
		p, _ := cleanRel(op.Path)
		if a.anyVariantPrefix(p) {
			a.setVariant(p)
		} else if n, ok := w.Lookup(p); ok {
			a.setConcrete(p, n)
		} else {
			a.setVariant(p)
		}
	case OpHardlink:
		dst, _ := cleanRel(op.Path)
		target, _ := cleanRel(op.Target)
		if a.variantAt(target) || a.anyVariantPrefix(target) || a.anyVariantPrefix(dst) {
			a.setVariant(dst)
		} else if n, ok := w.Lookup(dst); ok {
			a.setConcrete(dst, n)
		} else {
			a.setVariant(dst)
		}
	case OpReslice, OpChmod, OpSetProp:
		p, _ := cleanRel(op.Path)
		if a.variantAt(p) {
			a.setVariant(p)
		} else if n, ok := w.Lookup(p); ok {
			a.setConcrete(p, n)
		} else {
			a.setVariant(p)
		}
	}
	return nil
}

// ApplyGap joins every completion compatible with the gap's entry and exit
// checkpoints into the abstract state. effectiveSteps mirrors the reference
// enumerator's per-window depth so both engines reason about exactly the same
// operation sequences. Pinned attestations are exact in all histories; every
// cell the gap's primitive set can reach but the exit checkpoint does not
// re-pin is marked variant, which is precisely what forbids treating an
// in-gap alias re-pointing as safe inheritance.
func (a *AbstractState) ApplyGap(gap Gap, uni Universe, effectiveSteps int) {
	// Re-pin every attested exit cell (the signature boundary makes it exact).
	for _, e := range gap.Exit.Entries {
		p, err := cleanRel(e.Path)
		if err != nil {
			continue
		}
		if e.Missing {
			a.setAbsent(p)
		} else {
			a.setConcrete(p, e.Node)
		}
	}
	reachable := gapReachableNames(a, gap, uni)
	for name := range reachable {
		if !gap.inScope(name) {
			continue
		}
		// A cell can diverge between compatible histories only when the
		// window permits a primitive that touches it AND the exit boundary
		// does not re-pin an exact value. Cells outside both the scope and
		// the reachable name set are causally independent and stay concrete.
		if _, pinned := pinnedAt(gap.Exit, name); pinned {
			continue
		}
		if a.canDiverge(gap, name, effectiveSteps) {
			a.setVariant(name)
		}
	}
}

// canDiverge decides whether name could have different end states across
// checkpoint-compatible completions. Single-step windows over a currently
// concrete cell can only diverge if a mutating primitive that applies to this
// exact name is allowed; a purely additive primitive cannot change an
// already-bound concrete cell within one step.
func (a *AbstractState) canDiverge(gap Gap, name string, steps int) bool {
	cell, known := a.cells[name]
	// Primitives that can change an already-bound concrete cell in place.
	// Hardlink and move cannot overwrite an existing destination, so they
	// cannot mutate this exact cell within one step.
	mutatingKnown := gap.allows(OpRemove) || gap.allows(OpChmod) ||
		gap.allows(OpReslice) || gap.allows(OpSetProp)
	if steps <= 0 {
		steps = defaultMaxGapOps
	}
	if known && !cell.absent && cell.status == cellConcrete {
		// With two or more operations a remove followed by a same-name
		// mount/symlink/hardlink can restore the path while swapping the
		// underlying object; that is exactly the replacement the verifier
		// must refuse to inherit as safe.
		if steps >= 2 && gap.allows(OpRemove) &&
			(gap.allows(OpMount) || gap.allows(OpSymlink) || gap.allows(OpHardlink)) {
			return true
		}
		// A concrete binding diverges only via a mutating primitive; mount or
		// symlink creation cannot overwrite it in a single step.
		return mutatingKnown
	}
	// An absent or not-yet-known name can diverge via any creative primitive.
	creative := gap.allows(OpMount) || gap.allows(OpSymlink) ||
		gap.allows(OpHardlink) || gap.allows(OpMove)
	return creative || mutatingKnown
}

func pinnedAt(c Checkpoint, p string) (Attested, bool) {
	for _, e := range c.Entries {
		cp, err := cleanRel(e.Path)
		if err == nil && cp == p {
			return e, true
		}
	}
	return Attested{}, false
}

// gapReachableNames computes the conservative set of path cells the allowed
// primitive set can touch. Moves and hardlinks can pair any two universe
// names, so both operands are included; this preserves independence of
// branches that the window cannot name at all.
func gapReachableNames(a *AbstractState, gap Gap, uni Universe) map[string]struct{} {
	out := map[string]struct{}{}
	nameSet := map[string]struct{}{}
	for _, n := range uni.Names {
		nameSet[n] = struct{}{}
	}
	for _, e := range gap.Entry.Entries {
		if c, err := cleanRel(e.Path); err == nil {
			nameSet[c] = struct{}{}
		}
	}
	for _, e := range gap.Exit.Entries {
		if c, err := cleanRel(e.Path); err == nil {
			nameSet[c] = struct{}{}
		}
	}
	for n := range nameSet {
		if !gap.inScope(n) {
			continue
		}
		// Creative primitives can produce any in-scope name; in-place
		// mutators only reach names that currently hold a node.
		if gap.allows(OpMount) || gap.allows(OpSymlink) {
			out[n] = struct{}{}
		}
		if gap.allows(OpHardlink) || gap.allows(OpMove) {
			out[n] = struct{}{}
		}
		if gap.allows(OpRemove) || gap.allows(OpReslice) ||
			gap.allows(OpChmod) || gap.allows(OpSetProp) {
			if cell, ok := a.cells[n]; ok && !cell.absent && cell.status == cellConcrete {
				out[n] = struct{}{}
			}
		}
	}
	// Symlink targets may redirect resolution onto link-target names.
	if gap.allows(OpSymlink) {
		for _, t := range uni.LinkTargets {
			if c, err := cleanRel(t); err == nil {
				out[c] = struct{}{}
			}
		}
	}
	return out
}

func (a *AbstractState) variantAt(p string) bool {
	c, ok := a.cells[p]
	return ok && c.status == cellVariant
}

// anyVariantPrefix reports whether p itself or an ancestor cell is variant.
// A variant symlink on an ancestor makes every descendant resolution
// uncertain even when the descendant cell happens to look concrete.
func (a *AbstractState) anyVariantPrefix(p string) bool {
	if a.variantAt(p) {
		return true
	}
	for cur, _ := parentOf(p); cur != ""; {
		if a.variantAt(cur) {
			return true
		}
		dir, _ := parentOf(cur)
		cur = dir
	}
	return false
}

// Resolve mirrors World.Resolve on the abstract state. It returns the exact
// final node only when every traversed cell is concrete across all
// histories; any variant link, missing cell or boundary ambiguity yields
// ErrVariant.
func (a *AbstractState) Resolve(p string, opts ResolveOptions) (string, Node, error) {
	maxLinks := opts.MaxLinks
	if maxLinks <= 0 {
		maxLinks = 8
	}
	boundary, err := cleanBoundary(opts.Boundary)
	if err != nil {
		return "", Node{}, err
	}
	cur, err := cleanRel(p)
	if err != nil {
		return "", Node{}, err
	}
	links := 0
	visited := map[string]struct{}{}
	for {
		if !within(boundary, cur) {
			return "", Node{}, ErrBoundaryEscape
		}
		if a.anyVariantPrefix(cur) {
			return "", Node{}, ErrVariant
		}
		cell, ok := a.cells[cur]
		if !ok || cell.absent {
			return "", Node{}, ErrNotFound
		}
		if cell.status == cellVariant {
			return "", Node{}, ErrVariant
		}
		if cell.node.Kind == KindRegular {
			return cur, cell.node, nil
		}
		links++
		if links > maxLinks {
			return "", Node{}, ErrSymlinkLoop
		}
		if _, seen := visited[cur]; seen {
			return "", Node{}, ErrSymlinkLoop
		}
		visited[cur] = struct{}{}
		next, err := joinRel(parentDir(cur), cell.node.SymlinkTo)
		if err != nil {
			return "", Node{}, err
		}
		cur = next
	}
}
