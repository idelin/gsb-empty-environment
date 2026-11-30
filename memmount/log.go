package memmount

import "sort"

// Attested is one boundary-checked binding. An empty ObjectID with a
// non-empty Path asserts the absence of any binding at that path.
type Attested struct {
	Path    string
	Node    Node
	Missing bool
}

// Checkpoint is a signed partial state. Only the listed paths are certified;
// paths outside the attestation set remain unobservable to the verifier and
// are precisely what a gap window may mutate without contradicting the
// boundary.
type Checkpoint struct {
	Entries []Attested
}

// Gap is a disjoint missing-checkpoint window. AllowedOps restricts the
// primitive set that may occur inside the window (the signed boundary policy
// guarantees nothing else can appear). Entry and Exit certify the boundary
// states.
type Gap struct {
	AllowedOps []OpKind
	Entry      Checkpoint
	Exit       Checkpoint
	// Scope optionally restricts every in-gap operation to the subtree
	// rooted at this relative path. It is part of the signed boundary: a
	// gap scoped to "a" cannot causally touch branch "b", so independent
	// sibling branches remain recoverable. An empty scope is view-global.
	Scope string
	// MaxOps bounds the number of primitive operations the reference
	// enumeration considers per window; zero uses the engine default.
	MaxOps int
}

// Step is one element of a recovery log: either a concrete signed operation
// or a missing window.
type Step struct {
	Op  *Op
	Gap *Gap
}

// Log is an ordered recovery sequence.
type Log struct {
	Steps []Step
}

// AppendOp appends a concrete operation.
func (l *Log) AppendOp(op Op) { l.Steps = append(l.Steps, Step{Op: &op}) }

// AppendGap appends a disjoint missing window.
func (l *Log) AppendGap(g Gap) { l.Steps = append(l.Steps, Step{Gap: &g}) }

func (g *Gap) allows(k OpKind) bool {
	for _, a := range g.AllowedOps {
		if a == k {
			return true
		}
	}
	return false
}

// inScope reports whether p falls inside the gap's signed path scope.
func (g *Gap) inScope(p string) bool {
	if g.Scope == "" {
		return true
	}
	scope, err := cleanRel(g.Scope)
	if err != nil {
		return false
	}
	c, err := cleanRel(p)
	if err != nil {
		return false
	}
	return within(scope, c)
}

// Matches checks a world against a partial checkpoint: every attested path
// must have exactly the attested node, or be absent when Missing is set.
func (c Checkpoint) Matches(w *World) bool {
	for _, e := range c.Entries {
		p, err := cleanRel(e.Path)
		if err != nil {
			return false
		}
		got, ok := w.Lookup(p)
		if e.Missing {
			if ok {
				return false
			}
			continue
		}
		if !ok || got != e.Node {
			return false
		}
	}
	return true
}

// Universe is the finite domain over which gap completions are enumerated.
// It collects every name, object ID, sub-range, mask, propagation value and
// relative link target that the log and its checkpoints can refer to; the
// host may additionally register candidate names/values an attacker could
// reuse (e.g. a same-name mount source).
type Universe struct {
	Names        []string
	Objects      []ObjectID
	Ranges       []Range
	Masks        []Mask
	Propagations []Propagation
	LinkTargets  []string
	Boundaries   []string
}

// BuildUniverse derives the finite universe from a log and an initial world.
// Extra names registered by the host represent candidate paths an attacker
// could reuse for same-name re-creation inside a gap.
func BuildUniverse(initial *World, log Log, extraNames ...string) Universe {
	u := Universe{}
	nameSet := map[string]struct{}{}
	objSet := map[ObjectID]struct{}{}
	rangeSet := map[Range]struct{}{}
	maskSet := map[Mask]struct{}{}
	propSet := map[Propagation]struct{}{}
	linkSet := map[string]struct{}{}
	boundSet := map[string]struct{}{}

	addName := func(p string) {
		if c, err := cleanRel(p); err == nil {
			nameSet[c] = struct{}{}
		}
	}
	addNode := func(n Node) {
		propSet[n.Propagation] = struct{}{}
		if n.Kind == KindRegular {
			objSet[n.Object] = struct{}{}
			rangeSet[n.Range] = struct{}{}
			maskSet[n.Mask] = struct{}{}
		} else {
			linkSet[n.SymlinkTo] = struct{}{}
		}
	}

	if initial != nil {
		for p, n := range initial.nodes {
			addName(p)
			addNode(n)
		}
	}
	for _, x := range extraNames {
		addName(x)
	}
	for _, s := range log.Steps {
		switch {
		case s.Op != nil:
			collectOpUniverse(*s.Op, addName, addNode, boundSet)
		case s.Gap != nil:
			collectCheckpoint(s.Gap.Entry, addName, addNode)
			collectCheckpoint(s.Gap.Exit, addName, addNode)
		}
	}

	u.Names = sortedKeys(nameSet)
	u.Objects = sortedObj(objSet)
	for r := range rangeSet {
		u.Ranges = append(u.Ranges, r)
	}
	sort.Slice(u.Ranges, func(i, j int) bool {
		if u.Ranges[i].Offset != u.Ranges[j].Offset {
			return u.Ranges[i].Offset < u.Ranges[j].Offset
		}
		return u.Ranges[i].Len < u.Ranges[j].Len
	})
	for m := range maskSet {
		u.Masks = append(u.Masks, m)
	}
	sort.Slice(u.Masks, func(i, j int) bool { return u.Masks[i] < u.Masks[j] })
	for p := range propSet {
		u.Propagations = append(u.Propagations, p)
	}
	sort.Slice(u.Propagations, func(i, j int) bool { return u.Propagations[i] < u.Propagations[j] })
	for l := range linkSet {
		u.LinkTargets = append(u.LinkTargets, l)
	}
	sort.Strings(u.LinkTargets)
	for b := range boundSet {
		u.Boundaries = append(u.Boundaries, b)
	}
	sort.Strings(u.Boundaries)
	return u
}

func collectOpUniverse(op Op, addName func(string), addNode func(Node), boundSet map[string]struct{}) {
	addName(op.Path)
	if op.From != "" {
		addName(op.From)
	}
	if op.Target != "" {
		addName(op.Target)
	}
	if op.Boundary != "" {
		addName(op.Boundary)
		boundSet[op.Boundary] = struct{}{}
	}
	addNode(op.Node)
	// Re-slicing/chmod/setprop candidate values participate in gap
	// enumeration even when they first appear on concrete operations.
	if op.NewRange != (Range{}) {
		addNode(Node{Kind: KindRegular, Range: op.NewRange})
	}
	if op.Mask != 0 {
		addNode(Node{Kind: KindRegular, Mask: op.Mask})
	}
	if op.Prop != 0 {
		addNode(Node{Kind: KindRegular, Propagation: op.Prop})
	}
}

func collectCheckpoint(c Checkpoint, addName func(string), addNode func(Node)) {
	for _, e := range c.Entries {
		addName(e.Path)
		if !e.Missing {
			addNode(e.Node)
		}
	}
}

func sortedKeys(m map[string]struct{}) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}

func sortedObj(m map[ObjectID]struct{}) []ObjectID {
	out := make([]ObjectID, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}
