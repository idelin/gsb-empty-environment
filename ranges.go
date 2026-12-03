package homa

import "sort"

// span is a half-open byte range [lo, hi).
type span struct {
	lo uint64
	hi uint64
}

// spanSet is a canonical set of disjoint, non-adjacent spans.  It is used
// both for received-byte reassembly and for outstanding grant accounting.
type spanSet struct {
	spans []span
}

func (s *spanSet) empty() bool {
	return len(s.spans) == 0
}

func (s *spanSet) size() uint64 {
	var n uint64
	for _, sp := range s.spans {
		n += sp.hi - sp.lo
	}
	return n
}

func (s *spanSet) clear() {
	s.spans = s.spans[:0]
}

// add unions [lo, hi) into the set.  Adjacent spans are coalesced.
func (s *spanSet) add(lo, hi uint64) {
	if lo >= hi {
		return
	}
	i := sort.Search(len(s.spans), func(i int) bool { return s.spans[i].hi >= lo })
	if i > 0 && s.spans[i-1].hi >= lo {
		i--
	}
	mergedLo, mergedHi := lo, hi
	j := i
	for j < len(s.spans) && s.spans[j].lo <= mergedHi {
		if s.spans[j].lo < mergedLo {
			mergedLo = s.spans[j].lo
		}
		if s.spans[j].hi > mergedHi {
			mergedHi = s.spans[j].hi
		}
		j++
	}
	if j == i {
		s.spans = append(s.spans, span{})
		copy(s.spans[i+1:], s.spans[i:])
		s.spans[i] = span{lo: lo, hi: hi}
		return
	}
	s.spans[i] = span{lo: mergedLo, hi: mergedHi}
	s.spans = append(s.spans[:i+1], s.spans[j:]...)
}

// subtract removes [lo, hi) from the set, splitting spans where needed.
func (s *spanSet) subtract(lo, hi uint64) {
	if lo >= hi || len(s.spans) == 0 {
		return
	}
	out := make([]span, 0, len(s.spans)+1)
	for _, sp := range s.spans {
		if hi <= sp.lo || lo >= sp.hi {
			out = append(out, sp)
			continue
		}
		if sp.lo < lo {
			out = append(out, span{lo: sp.lo, hi: lo})
		}
		if hi < sp.hi {
			out = append(out, span{lo: hi, hi: sp.hi})
		}
	}
	s.spans = out
}

// gaps returns the sub-ranges of [lo, hi) not covered by the set.
func (s *spanSet) gaps(lo, hi uint64) []span {
	if lo >= hi {
		return nil
	}
	var out []span
	cur := lo
	for _, sp := range s.spans {
		if sp.hi <= cur {
			continue
		}
		if sp.lo >= hi {
			break
		}
		if sp.lo > cur {
			out = append(out, span{lo: cur, hi: min64(sp.lo, hi)})
		}
		if sp.hi > cur {
			cur = sp.hi
		}
		if cur >= hi {
			break
		}
	}
	if cur < hi {
		out = append(out, span{lo: cur, hi: hi})
	}
	return out
}

// contiguousEnd returns the largest end offset reachable by walking covered
// bytes from start, capped at limit.
func (s *spanSet) contiguousEnd(start, limit uint64) uint64 {
	cur := start
	for _, sp := range s.spans {
		if sp.hi <= cur {
			continue
		}
		if sp.lo > cur {
			break
		}
		cur = sp.hi
		if cur >= limit {
			return limit
		}
	}
	if cur > limit {
		return limit
	}
	return cur
}

func min64(a, b uint64) uint64 {
	if a < b {
		return a
	}
	return b
}

func max64(a, b uint64) uint64 {
	if a > b {
		return a
	}
	return b
}
