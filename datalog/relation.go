package datalog

import (
	"fmt"
	"sort"
)

// Value is a ground constant stored in a relation.
type Value = any

// Tuple is a ground fact: one constant per predicate argument position.
type Tuple []Value

func (t Tuple) key() string {
	var b []byte
	for _, v := range t {
		b = append(b, valueKey(v)...)
		b = append(b, '|')
	}
	return string(b)
}

func valueEquals(a, b Value) bool {
	if an, ok := numeric(a); ok {
		if bn, ok := numeric(b); ok {
			return an == bn
		}
		return false
	}
	return a == b
}

func numeric(v Value) (float64, bool) {
	switch n := v.(type) {
	case int:
		return float64(n), true
	case int64:
		return float64(n), true
	case float64:
		return n, true
	case float32:
		return float64(n), true
	default:
		return 0, false
	}
}

type relationIndex struct {
	pos     int
	buckets map[string][]Tuple
}

// Relation is a set of tuples with lazily maintained single-column hash
// indexes that make constant/variable-position probes avoid full scans.
type Relation struct {
	Arity int
	facts map[string]Tuple
	idx   map[int]*relationIndex
}

// NewRelation creates an empty relation of the given arity.
func NewRelation(arity int) *Relation {
	return &Relation{
		Arity: arity,
		facts: make(map[string]Tuple),
		idx:   make(map[int]*relationIndex),
	}
}

// Len returns the number of distinct facts in the relation.
func (r *Relation) Len() int { return len(r.facts) }

// Add inserts a tuple and reports whether it was previously absent.
func (r *Relation) Add(t Tuple) bool {
	k := t.key()
	if _, ok := r.facts[k]; ok {
		return false
	}
	cp := append(Tuple(nil), t...)
	r.facts[k] = cp
	for _, ix := range r.idx {
		ik := valueKey(cp[ix.pos])
		ix.buckets[ik] = append(ix.buckets[ik], cp)
	}
	return true
}

// Contains reports whether the tuple is a member of the relation.
func (r *Relation) Contains(t Tuple) bool {
	_, ok := r.facts[t.key()]
	return ok
}

// All returns every stored tuple in deterministic (lexicographic) order.
func (r *Relation) All() []Tuple {
	out := make([]Tuple, 0, len(r.facts))
	for _, t := range r.facts {
		out = append(out, append(Tuple(nil), t...))
	}
	sort.Slice(out, func(i, j int) bool { return tupleLess(out[i], out[j]) })
	return out
}

func (r *Relation) ensureIndex(pos int) *relationIndex {
	if ix, ok := r.idx[pos]; ok {
		return ix
	}
	ix := &relationIndex{pos: pos, buckets: make(map[string][]Tuple)}
	for _, t := range r.facts {
		ik := valueKey(t[pos])
		ix.buckets[ik] = append(ix.buckets[ik], t)
	}
	r.idx[pos] = ix
	return ix
}

// Candidates enumerates tuples matching the atom's current binding. Every
// enumerated tuple is charged as one probe against stats.
func (r *Relation) Candidates(atom Atom, b binding, stats *Stats) []Tuple {
	if len(atom.Args) != r.Arity {
		return nil
	}
	bestPos := -1
	var bestVal Value
	for pos, arg := range atom.Args {
		if v, ok := resolve(arg, b); ok {
			bestPos = pos
			bestVal = v
			break
		}
	}
	if bestPos < 0 {
		out := make([]Tuple, 0, len(r.facts))
		for _, t := range r.facts {
			out = append(out, t)
		}
		stats.Probes += len(out)
		return out
	}
	ix := r.ensureIndex(bestPos)
	candidates := ix.buckets[valueKey(bestVal)]
	stats.Probes += len(candidates)
	return candidates
}

// Match reports whether any tuple unifies with the atom under the binding.
func (r *Relation) Match(atom Atom, b binding, stats *Stats) bool {
	for _, t := range r.Candidates(atom, b, stats) {
		if _, ok := unify(atom, t, b); ok {
			return true
		}
	}
	return false
}

func tupleLess(a, b Tuple) bool {
	for i := range a {
		as := valueKey(a[i])
		bs := valueKey(b[i])
		if as != bs {
			return as < bs
		}
	}
	return false
}

func valueKey(v Value) string { return fmt.Sprintf("%T:%v", v, v) }
