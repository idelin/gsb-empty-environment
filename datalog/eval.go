package datalog

import (
	"fmt"
	"sort"
)

// Stats counts the work performed by an evaluation run.
type Stats struct {
	// Probes is the number of relation tuples examined during joins and
	// negation tests. It measures redundant derivation work independently
	// of wall-clock timing.
	Probes int
	// Rounds is the number of fixpoint iterations across recursive groups.
	Rounds int
	// Derivations is the number of distinct head tuples inserted.
	Derivations int
}

// binding maps variable names to ground values during a join.
type binding map[string]Value

func resolve(t Term, b binding) (Value, bool) {
	switch x := t.(type) {
	case Variable:
		v, ok := b[string(x)]
		return v, ok
	case Constant:
		return x.Value, true
	default:
		return nil, false
	}
}

// unify matches an atom against a tuple under an existing binding. A new
// binding is allocated only when the tuple introduces previously unbound
// variables (copy-on-write).
func unify(a Atom, t Tuple, b binding) (binding, bool) {
	if len(a.Args) != len(t) {
		return nil, false
	}
	out := b
	for i, arg := range a.Args {
		switch x := arg.(type) {
		case Variable:
			if v, ok := out[string(x)]; ok {
				if !valueEquals(v, t[i]) {
					return nil, false
				}
			} else {
				cp := make(binding, len(b)+1)
				for k, val := range out {
					cp[k] = val
				}
				cp[string(x)] = t[i]
				out = cp
			}
		case Constant:
			if !valueEquals(x.Value, t[i]) {
				return nil, false
			}
		}
	}
	return out, true
}

func compareValues(a, b Value) (int, bool) {
	an, aNum := numeric(a)
	bn, bNum := numeric(b)
	if aNum && bNum {
		switch {
		case an < bn:
			return -1, true
		case an > bn:
			return 1, true
		default:
			return 0, true
		}
	}
	as, aStr := a.(string)
	bs, bStr := b.(string)
	if aStr && bStr {
		switch {
		case as < bs:
			return -1, true
		case as > bs:
			return 1, true
		default:
			return 0, true
		}
	}
	return 0, false
}

func evalConstraint(c Constraint, b binding) bool {
	lv, lok := resolve(c.Left, b)
	rv, rok := resolve(c.Right, b)
	if !lok || !rok {
		return false
	}
	switch c.Op {
	case OpEq:
		return valueEquals(lv, rv)
	case OpNe:
		return !valueEquals(lv, rv)
	case OpLt, OpLe, OpGt, OpGe:
		cmp, ok := compareValues(lv, rv)
		if !ok {
			return false
		}
		switch c.Op {
		case OpLt:
			return cmp < 0
		case OpLe:
			return cmp <= 0
		case OpGt:
			return cmp > 0
		default:
			return cmp >= 0
		}
	default:
		return false
	}
}

// evalRule performs a nested-loop multiway join of the rule body. When
// deltaPreds is non-nil, each literal whose predicate is in that set is probed
// against its delta relation exactly once (semi-naive); every other literal
// uses the full relation. Negated literals act as set-membership tests.
func evalRule(cr compiledRule, db map[string]*Relation, deltas map[string]*Relation,
	deltaPreds map[string]bool, pivot string, stats *Stats) []Tuple {

	if len(cr.rule.Body) == 0 {
		head := make(Tuple, len(cr.rule.Head.Args))
		for i, arg := range cr.rule.Head.Args {
			con, ok := arg.(Constant)
			if !ok {
				return nil
			}
			head[i] = con.Value
		}
		return []Tuple{head}
	}

	var positives []Literal
	var negatives []Literal
	for _, lit := range cr.rule.Body {
		if lit.Negated {
			negatives = append(negatives, lit)
		} else {
			positives = append(positives, lit)
		}
	}
	if pivot != "" {
		sort.SliceStable(positives, func(i, j int) bool {
			return positives[i].Pred == pivot && positives[j].Pred != pivot
		})
	}

	bindings := []binding{{}}
	for _, lit := range positives {
		useDelta := deltaPreds != nil && deltaPreds[lit.Pred]
		rel := db[lit.Pred]
		if useDelta {
			rel = deltas[lit.Pred]
		}
		if rel == nil {
			bindings = nil
			break
		}
		hasConstant := false
		for _, arg := range lit.Atom.Args {
			if _, ok := arg.(Constant); ok {
				hasConstant = true
				break
			}
		}
		freeScan := !hasConstant
		var freeCandidates []Tuple
		if freeScan {
			freeCandidates = rel.All()
			stats.Probes += len(freeCandidates)
		}
		var next []binding
		for _, b := range bindings {
			fullyFree := freeScan
			if fullyFree {
				for _, arg := range lit.Atom.Args {
					if v, ok := arg.(Variable); ok {
						if _, bound := b[string(v)]; bound {
							fullyFree = false
							break
						}
					}
				}
			}
			var candidates []Tuple
			if fullyFree {
				candidates = freeCandidates
			} else {
				candidates = rel.Candidates(lit.Atom, b, stats)
			}
			for _, t := range candidates {
				if nb, ok := unify(lit.Atom, t, b); ok {
					next = append(next, nb)
				}
			}
		}
		bindings = next
		if len(bindings) == 0 {
			break
		}
	}

	var results []Tuple
	for _, b := range bindings {
		ok := true
		for _, neg := range negatives {
			rel := db[neg.Pred]
			if rel == nil {
				continue
			}
			if rel.Match(neg.Atom, b, stats) {
				ok = false
				break
			}
		}
		if !ok {
			continue
		}
		for _, con := range cr.rule.Constraints {
			if !evalConstraint(con, b) {
				ok = false
				break
			}
		}
		if !ok {
			continue
		}
		head := make(Tuple, len(cr.rule.Head.Args))
		for i, arg := range cr.rule.Head.Args {
			v, _ := resolve(arg, b)
			head[i] = v
		}
		results = append(results, head)
	}
	return results
}

// Eval runs the semi-naive fixpoint over the supplied EDB facts.
func (c *Compiled) Eval(edb map[string][]Tuple) (map[string]*Relation, Stats, error) {
	return c.evaluate(edb, false)
}

// EvalNaive runs the naive (full re-derivation every round) fixpoint using the
// same join machinery, intended for differential testing against Eval.
func (c *Compiled) EvalNaive(edb map[string][]Tuple) (map[string]*Relation, Stats, error) {
	return c.evaluate(edb, true)
}

func (c *Compiled) evaluate(edb map[string][]Tuple, naive bool) (map[string]*Relation, Stats, error) {
	db := make(map[string]*Relation, len(c.Preds))
	for _, pred := range c.Preds {
		db[pred] = NewRelation(c.Arity[pred])
	}
	for pred, facts := range edb {
		rel, ok := db[pred]
		if !ok {
			return nil, Stats{}, fmt.Errorf("unknown EDB predicate %q", pred)
		}
		for _, t := range facts {
			if len(t) != rel.Arity {
				return nil, Stats{}, fmt.Errorf("EDB fact %v has wrong arity for %s (want %d)", t, pred, rel.Arity)
			}
			rel.Add(t)
		}
	}

	var stats Stats
	for _, group := range c.groups {
		if naive {
			c.evalNaiveGroup(group, db, &stats)
		} else {
			c.evalSemiNaiveGroup(group, db, &stats)
		}
	}
	return db, stats, nil
}

func (c *Compiled) evalNaiveGroup(group ruleGroup, db map[string]*Relation, stats *Stats) {
	for {
		stats.Rounds++
		added := 0
		for _, cr := range group.rules {
			for _, head := range evalRule(cr, db, nil, nil, "", stats) {
				pred := cr.rule.Head.Pred
				if len(head) != db[pred].Arity {
					continue
				}
				if db[pred].Add(head) {
					added++
					stats.Derivations++
				}
			}
		}
		if added == 0 {
			return
		}
	}
}

func (c *Compiled) evalSemiNaiveGroup(group ruleGroup, db map[string]*Relation, stats *Stats) {
	members := make(map[string]bool)
	for _, cr := range group.rules {
		members[cr.rule.Head.Pred] = true
	}

	// Single-pass seed: every rule is evaluated once against the facts that
	// exist before this SCC runs. Recursive predicates are still empty here,
	// so this round derives exactly the base facts of the SCC.
	stats.Rounds++
	deltas := make(map[string]*Relation)
	for pred := range members {
		deltas[pred] = NewRelation(db[pred].Arity)
	}
	for _, cr := range group.rules {
		pred := cr.rule.Head.Pred
		for _, head := range evalRule(cr, db, nil, nil, "", stats) {
			if len(head) != db[pred].Arity {
				continue
			}
			if db[pred].Add(head) {
				deltas[pred].Add(head)
				stats.Derivations++
			}
		}
	}

	// Strict semi-naive fixpoint: each round joins only the previous round's
	// delta against the full relations, so already-seen facts are never
	// re-joined.
	for groupHasDelta(deltas) {
		stats.Rounds++
		deltaPreds := make(map[string]bool)
		for pred, rel := range deltas {
			if rel.Len() > 0 {
				deltaPreds[pred] = true
			}
		}

		next := make(map[string]*Relation)
		for _, cr := range group.rules {
			pivot := firstDeltaPredicate(cr, deltaPreds)
			if pivot == "" {
				continue
			}
			for _, head := range evalRule(cr, db, deltas, deltaPreds, pivot, stats) {
				pred := cr.rule.Head.Pred
				if len(head) != db[pred].Arity {
					continue
				}
				if next[pred] == nil {
					next[pred] = NewRelation(db[pred].Arity)
				}
				next[pred].Add(head)
			}
		}

		newDeltas := make(map[string]*Relation)
		for pred := range members {
			newDeltas[pred] = NewRelation(db[pred].Arity)
		}
		for pred, rel := range next {
			for _, t := range rel.All() {
				if db[pred].Add(t) {
					newDeltas[pred].Add(t)
					stats.Derivations++
				}
			}
		}
		deltas = newDeltas
	}
}

func groupHasDelta(deltas map[string]*Relation) bool {
	for _, rel := range deltas {
		if rel.Len() > 0 {
			return true
		}
	}
	return false
}

func firstDeltaPredicate(cr compiledRule, deltaPreds map[string]bool) string {
	for _, lit := range cr.rule.Body {
		if !lit.Negated && deltaPreds[lit.Pred] {
			return lit.Pred
		}
	}
	return ""
}

// Query returns the sorted facts of a predicate after evaluation.
func Query(db map[string]*Relation, pred string) []Tuple {
	rel, ok := db[pred]
	if !ok {
		return nil
	}
	return rel.All()
}
