package qstats

import "math/big"

// Cond is the normalized conjunction of all predicates on one column. It
// separates NULL-row policy from the non-NULL value filter so that MCV exact
// hits, histogram interpolation and NULL ratio compose without double
// counting.
type Cond struct {
	Column string

	// IncludeNull reports whether NULL rows satisfy the combined condition.
	IncludeNull bool
	// Contradiction reports that the non-NULL filter is impossible
	// (e.g. col IS NULL AND col = 1).
	Contradiction bool

	HasEq bool
	Eq    any

	HasIn bool
	In    []any

	// Ranges are intersected.
	Ranges []Range

	// Exclude lists exact values rejected by <> / IS DISTINCT FROM.
	Exclude []any
}

func (c *Cond) inContains(v any) bool {
	for _, x := range c.In {
		if valuesEqual(x, v) {
			return true
		}
	}
	return false
}

func dedupValues(vs []any) []any {
	seen := make(map[string]int, len(vs))
	out := make([]any, 0, len(vs))
	for _, v := range vs {
		k := canonKey(v)
		if _, ok := seen[k]; ok {
			continue
		}
		seen[k] = len(out)
		out = append(out, v)
	}
	return out
}

func (c *Cond) addEq(v any) {
	if c.HasEq {
		if !valuesEqual(c.Eq, v) {
			c.Contradiction = true
		}
		return
	}
	if c.HasIn && !c.inContains(v) {
		c.Contradiction = true
		return
	}
	c.HasEq = true
	c.Eq = v
}

func (c *Cond) addIn(vs []any) {
	vs = dedupValues(vs)
	if len(vs) == 0 {
		c.Contradiction = true
		return
	}
	if c.HasEq {
		if !c.inContains(c.Eq) {
			c.Contradiction = true
		}
		return
	}
	if c.HasIn {
		inter := make([]any, 0, len(c.In))
		for _, v := range c.In {
			for _, w := range vs {
				if valuesEqual(v, w) {
					inter = append(inter, v)
					break
				}
			}
		}
		c.In = dedupValues(inter)
		if len(c.In) == 0 {
			c.Contradiction = true
		}
		return
	}
	c.HasIn = true
	c.In = vs
}

// atomNullMatches reports whether a NULL row satisfies a single atom under
// SQL null semantics.
func atomNullMatches(a *Atom) bool {
	switch a.Op {
	case OpIsNull:
		return true
	case OpNotDistinctFrom:
		return a.Value == nil
	case OpDistinctFrom:
		return a.Value != nil
	default:
		return false
	}
}

func shiftInteger(v any, delta int64) (any, bool) {
	n, ok := asBigInt(v)
	if !ok {
		return nil, false
	}
	n = new(big.Int).Add(n, big.NewInt(delta))
	if !n.IsInt64() {
		return nil, false
	}
	return n.Int64(), true
}

// comparisonRange normalizes a comparison atom into a Range. For integral
// columns, strict inequalities are shifted by one integer step so the
// linear interpolation works on inclusive value coordinates.
func (cs *ColumnStats) comparisonRange(op Op, v any) Range {
	switch op {
	case OpLt:
		if cs.Kind == KindInt {
			if nv, ok := shiftInteger(v, -1); ok {
				return Range{HasHi: true, Hi: nv}
			}
		}
		return Range{HasHi: true, Hi: v, HiOpen: true}
	case OpLe:
		return Range{HasHi: true, Hi: v}
	case OpGt:
		if cs.Kind == KindInt {
			if nv, ok := shiftInteger(v, 1); ok {
				return Range{HasLo: true, Lo: nv}
			}
		}
		return Range{HasLo: true, Lo: v, LoOpen: true}
	case OpGe:
		return Range{HasLo: true, Lo: v}
	default:
		return Range{}
	}
}

func (c *Cond) mergeAtom(a *Atom, cs *ColumnStats) {
	switch a.Op {
	case OpIsNull:
		// NULL rows are handled by IncludeNull; non-NULL rows cannot match.
		c.Contradiction = true
	case OpIsNotNull:
		// All non-NULL rows match; the default filter already excludes NULL.
	case OpEq:
		if a.Value == nil {
			c.Contradiction = true
		} else {
			c.addEq(a.Value)
		}
	case OpNotDistinctFrom:
		if a.Value == nil {
			c.Contradiction = true
		} else {
			c.addEq(a.Value)
		}
	case OpDistinctFrom:
		if a.Value != nil {
			c.Exclude = append(c.Exclude, a.Value)
		}
	case OpNe:
		if a.Value == nil {
			c.Contradiction = true
		} else {
			c.Exclude = append(c.Exclude, a.Value)
		}
	case OpIn:
		vals := make([]any, 0, len(a.Values))
		for _, v := range a.Values {
			if v != nil {
				vals = append(vals, v)
			}
		}
		c.addIn(vals)
	case OpLt, OpLe, OpGt, OpGe:
		c.Ranges = append(c.Ranges, cs.comparisonRange(a.Op, a.Value))
	case OpBetween:
		c.Ranges = append(c.Ranges, Range{Lo: a.Lo, Hi: a.Hi, HasLo: true, HasHi: true})
	case OpColNotDistinct, OpColDistinct:
		// Cross-column atoms are handled by the catalog joint path.
	}
}

// BuildCond merges all atoms referencing cs.Column into one normalized Cond.
// The atoms are assumed to be joined by AND.
func (cs *ColumnStats) BuildCond(atoms []*Atom) *Cond {
	c := &Cond{Column: cs.Name}
	includeNull := true
	for _, a := range atoms {
		includeNull = includeNull && atomNullMatches(a)
		c.mergeAtom(a, cs)
	}
	c.IncludeNull = includeNull
	c.resolve()
	return c
}

func (c *Cond) resolve() {
	if c.Contradiction {
		return
	}

	// Remove excluded values from an IN set.
	if c.HasIn && len(c.Exclude) > 0 {
		kept := c.In[:0]
		for _, v := range c.In {
			excluded := false
			for _, ex := range c.Exclude {
				if valuesEqual(v, ex) {
					excluded = true
					break
				}
			}
			if !excluded {
				kept = append(kept, v)
			}
		}
		c.In = dedupValues(kept)
		if len(c.In) == 0 {
			c.Contradiction = true
			return
		}
	}

	for _, ex := range c.Exclude {
		if c.HasEq && valuesEqual(c.Eq, ex) {
			c.Contradiction = true
			return
		}
	}

	if len(c.Ranges) > 0 {
		eff, ok := IntersectRanges(c.Ranges)
		if !ok {
			c.Contradiction = true
			return
		}
		c.Ranges = []Range{eff}
		if c.HasEq && !eff.Contains(c.Eq) {
			c.Contradiction = true
			return
		}
	}

	if c.HasEq && c.HasIn && !c.inContains(c.Eq) {
		c.Contradiction = true
	}
}

// matchNonNil tests a concrete non-NULL MCV representative against the
// normalized non-NULL filter.
func (c *Cond) matchNonNil(v any) bool {
	if c == nil || c.Contradiction || v == nil {
		return false
	}
	if c.HasEq && !valuesEqual(v, c.Eq) {
		return false
	}
	if c.HasIn && !c.inContains(v) {
		return false
	}
	for _, r := range c.Ranges {
		if !r.Contains(v) {
			return false
		}
	}
	for _, ex := range c.Exclude {
		if valuesEqual(v, ex) {
			return false
		}
	}
	return true
}

// histCount estimates the number of histogram-population rows satisfying the
// non-NULL filter. It performs cross-bucket linear interpolation for ranges,
// uniform density for non-MCV points/IN members, and subtracts excluded
// non-MCV points. MCV values return zero density so exact MCV hits are never
// counted twice.
func (c *Cond) histCount(h *Histogram, mcv *MCV) float64 {
	if c == nil || h == nil || h.Total == 0 || c.Contradiction {
		return 0
	}
	eff, hasRange := Range{}, false
	if len(c.Ranges) > 0 {
		eff, hasRange = IntersectRanges(c.Ranges)
		if !hasRange {
			return 0
		}
	}

	var est float64
	switch {
	case c.HasEq:
		if hasRange && !eff.Contains(c.Eq) {
			return 0
		}
		est = h.pointCount(c.Eq, mcv)
	case c.HasIn:
		for _, v := range c.In {
			if hasRange && !eff.Contains(v) {
				continue
			}
			est += h.pointCount(v, mcv)
		}
		if est > float64(h.Total) {
			est = float64(h.Total)
		}
	default:
		est = h.intervalCount(eff)
	}

	for _, ex := range c.Exclude {
		if c.HasEq {
			break
		}
		if !hasRange || eff.Contains(ex) {
			est -= h.pointCount(ex, mcv)
		}
	}
	return clampRange(est, 0, float64(h.Total))
}

// SelectCond evaluates a normalized condition against column statistics and
// returns a selectivity guaranteed to lie in [0,1].
func (cs *ColumnStats) SelectCond(c *Cond) float64 {
	if cs == nil || cs.N <= 0 || c == nil {
		return 0
	}
	hit := 0.0
	if c.IncludeNull {
		hit += float64(cs.NullCount)
	}
	if !c.Contradiction {
		if cs.MCV != nil {
			for i := range cs.MCV.Entries {
				entry := &cs.MCV.Entries[i]
				if c.matchNonNil(entry.Value) {
					hit += float64(entry.Count)
				}
			}
		}
		hit += c.histCount(cs.Hist, cs.MCV)
	}
	return clamp01(hit / float64(cs.N))
}

// HistFraction returns the condition match rate inside the post-MCV histogram
// population (in [0,1]). It feeds the joint residual correction.
func (cs *ColumnStats) HistFraction(c *Cond) float64 {
	if cs == nil || cs.Hist == nil || cs.Hist.Total == 0 || c == nil || c.Contradiction {
		return 0
	}
	return clamp01(c.histCount(cs.Hist, cs.MCV) / float64(cs.Hist.Total))
}

// SelectivityAtom estimates a single column atom.
func (cs *ColumnStats) SelectivityAtom(a *Atom) float64 {
	return cs.SelectCond(cs.BuildCond([]*Atom{a}))
}
