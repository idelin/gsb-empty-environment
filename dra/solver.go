package dra

import (
	"fmt"
	"sort"
)

// Solve searches all provided nodes for a complete allocation of claim.
//
// existing describes devices that are already allocated, usually by other
// claims. Non-admin existing devices are unavailable and their counter
// consumption is removed from the initial balances. Admin existing devices are
// ignored for both purposes.
//
// The returned allocation is always on one node. Candidates are explored
// deterministically, and the best complete solution is selected by:
//
//  1. FirstAvailable alternative order (earlier alternatives are preferred),
//  2. fewest partially-used shared-counter pools (fragmentation),
//  3. lexicographically smallest (device, pool, slice) references in request
//     order, and
//  4. lexicographically smallest node name.
//
// If no complete allocation exists, the error wraps ErrUnsatisfiable.
func Solve(nodes []Node, claim *ResourceClaim, existing []ExistingAllocation) (*AllocationResult, error) {
	compiled, err := compileClaim(claim)
	if err != nil {
		return nil, err
	}
	invs, names, err := buildInventories(nodes)
	if err != nil {
		return nil, err
	}
	if err := applyExisting(invs, existing); err != nil {
		return nil, err
	}

	var best *solution
	for _, name := range names {
		s := newSearch(invs[name], compiled)
		s.run()
		if s.best != nil && (best == nil || s.best.score.less(best.score)) {
			best = s.best
		}
	}
	if best == nil {
		return nil, fmt.Errorf("%w: claim %q cannot be allocated on any of %d nodes", ErrUnsatisfiable, claim.Name, len(nodes))
	}
	return buildResult(invs[best.node], compiled, best), nil
}

// SolveNode is Solve restricted to a single node.
func SolveNode(node Node, claim *ResourceClaim, existing []ExistingAllocation) (*AllocationResult, error) {
	return Solve([]Node{node}, claim, existing)
}

// SolveSlices groups ResourceSlices by their Node field and solves on the
// resulting node set. Every slice must have a non-empty Node.
func SolveSlices(slices []ResourceSlice, claim *ResourceClaim, existing []ExistingAllocation) (*AllocationResult, error) {
	grouped := make(map[string][]ResourceSlice)
	for i := range slices {
		slice := slices[i]
		if slice.Node == "" {
			return nil, invalid("slice %q has an empty node", slice.DisplayName())
		}
		grouped[slice.Node] = append(grouped[slice.Node], slice)
	}
	names := make([]string, 0, len(grouped))
	for name := range grouped {
		names = append(names, name)
	}
	sort.Strings(names)
	nodes := make([]Node, 0, len(names))
	for _, name := range names {
		nodes = append(nodes, Node{Name: name, Slices: grouped[name]})
	}
	return Solve(nodes, claim, existing)
}

type constraintHit struct {
	ci    int
	key   string
	match bool
}

type constraintState struct {
	matchKey   string
	matchCount int
	distinct   map[string]int
}

type choice struct {
	altIndex int
	altName  string
	devices  []*deviceInfo
}

type score struct {
	altRanks      []int
	fragmentation int
	refs          [][]DeviceRef
	node          string
}

func (a score) less(b score) bool {
	for i := range a.altRanks {
		if a.altRanks[i] != b.altRanks[i] {
			return a.altRanks[i] < b.altRanks[i]
		}
	}
	if a.fragmentation != b.fragmentation {
		return a.fragmentation < b.fragmentation
	}
	for i := range a.refs {
		aa, bb := a.refs[i], b.refs[i]
		for j := 0; j < len(aa) && j < len(bb); j++ {
			if aa[j] != bb[j] {
				return deviceRefLess(aa[j], bb[j])
			}
		}
		if len(aa) != len(bb) {
			return len(aa) < len(bb)
		}
	}
	return a.node < b.node
}

type solution struct {
	score      score
	node       string
	choices    []choice
	remaining  map[counterKey]int64
	fragmented []counterKey
}

type search struct {
	inv           *inventory
	claim         *compiledClaim
	used          map[deviceKey]bool
	remaining     map[counterKey]int64
	choices       []choice
	constraints   []constraintState
	selectorCache map[*compiledAlternative]map[*deviceInfo]bool
	best          *solution
	done          bool
}

func newSearch(inv *inventory, claim *compiledClaim) *search {
	s := &search{
		inv:           inv,
		claim:         claim,
		used:          make(map[deviceKey]bool, len(inv.used)),
		remaining:     make(map[counterKey]int64, len(inv.counters)),
		choices:       make([]choice, len(claim.requests)),
		constraints:   make([]constraintState, len(claim.constraints)),
		selectorCache: make(map[*compiledAlternative]map[*deviceInfo]bool),
	}
	for key, used := range inv.used {
		if used {
			s.used[key] = true
		}
	}
	for key, counter := range inv.counters {
		s.remaining[key] = counter.remaining
	}
	for i := range s.constraints {
		s.constraints[i].distinct = make(map[string]int)
	}
	return s
}

func (s *search) run() {
	s.solveRequest(0)
}

// solveRequest returns true when at least one complete solution exists under
// the current prefix. FirstAvailable alternatives are tried in order and later
// alternatives are only considered when all earlier ones are impossible.
func (s *search) solveRequest(i int) bool {
	if s.done {
		return true
	}
	if i == len(s.claim.requests) {
		s.complete()
		return true
	}
	req := &s.claim.requests[i]
	for altIndex := range req.alts {
		s.choices[i] = choice{
			altIndex: altIndex,
			altName:  req.alts[altIndex].name,
		}
		found := s.chooseAlternative(i, req, &req.alts[altIndex])
		s.choices[i] = choice{}
		if found || s.done {
			return true
		}
	}
	return false
}

func (s *search) chooseAlternative(i int, req *compiledRequest, alt *compiledAlternative) bool {
	candidates := s.candidates(req, alt)
	switch alt.mode {
	case All:
		if len(candidates) == 0 {
			return false
		}
		return s.chooseAll(i, req, candidates, 0)
	case ExactCount:
		if len(candidates) < alt.count {
			return false
		}
		return s.chooseExact(i, req, candidates, alt.count, 0)
	default:
		return false
	}
}

func (s *search) candidates(req *compiledRequest, alt *compiledAlternative) []*deviceInfo {
	candidates := make([]*deviceInfo, 0, len(s.inv.devices))
	for _, dev := range s.inv.devices {
		if !req.admin && s.used[dev.key] {
			continue
		}
		if !s.matches(alt, dev) {
			continue
		}
		if !req.admin && !s.countersFit(dev) {
			continue
		}
		candidates = append(candidates, dev)
	}
	return candidates
}

func (s *search) matches(alt *compiledAlternative, dev *deviceInfo) bool {
	cache := s.selectorCache[alt]
	if cache == nil {
		cache = make(map[*deviceInfo]bool, len(s.inv.devices))
		s.selectorCache[alt] = cache
	}
	if matched, ok := cache[dev]; ok {
		return matched
	}
	matched := true
	for _, selector := range alt.selectors {
		ok, err := selector.Eval(dev.attrs, dev.capacity)
		if err != nil || !ok {
			matched = false
			break
		}
	}
	cache[dev] = matched
	return matched
}

func (s *search) countersFit(dev *deviceInfo) bool {
	for _, ck := range dev.consumeIn {
		if s.remaining[ck] < dev.consumes[ck] {
			return false
		}
	}
	return true
}

func (s *search) chooseExact(i int, req *compiledRequest, candidates []*deviceInfo, need, start int) bool {
	if s.done {
		return true
	}
	if need == 0 {
		return s.solveRequest(i + 1)
	}
	if len(candidates)-start < need {
		return false
	}
	found := false
	last := len(candidates) - need
	for j := start; j <= last; j++ {
		if s.done {
			break
		}
		dev := candidates[j]
		if !s.addDevice(i, req, dev) {
			continue
		}
		if s.chooseExact(i, req, candidates, need-1, j+1) {
			found = true
		}
		s.removeDevice(i, req, dev)
	}
	return found || s.done
}

func (s *search) chooseAll(i int, req *compiledRequest, candidates []*deviceInfo, index int) bool {
	if s.done {
		return true
	}
	if index == len(candidates) {
		return s.solveRequest(i + 1)
	}
	dev := candidates[index]
	if !s.addDevice(i, req, dev) {
		return false
	}
	found := s.chooseAll(i, req, candidates, index+1)
	s.removeDevice(i, req, dev)
	return found || s.done
}

func (s *search) addDevice(i int, req *compiledRequest, dev *deviceInfo) bool {
	hits, ok := s.constraintKeys(req.name, dev)
	if !ok || !s.hitsAllowed(hits) {
		return false
	}
	if !req.admin {
		if s.used[dev.key] {
			return false
		}
		for _, ck := range dev.consumeIn {
			if s.remaining[ck] < dev.consumes[ck] {
				return false
			}
		}
		s.used[dev.key] = true
		for _, ck := range dev.consumeIn {
			s.remaining[ck] -= dev.consumes[ck]
		}
	}
	s.applyHits(hits)
	s.choices[i].devices = append(s.choices[i].devices, dev)
	return true
}

func (s *search) removeDevice(i int, req *compiledRequest, dev *deviceInfo) {
	hits, _ := s.constraintKeys(req.name, dev)
	s.undoHits(hits)
	if !req.admin {
		for _, ck := range dev.consumeIn {
			s.remaining[ck] += dev.consumes[ck]
		}
		delete(s.used, dev.key)
	}
	n := len(s.choices[i].devices)
	if n > 0 && s.choices[i].devices[n-1] == dev {
		s.choices[i].devices = s.choices[i].devices[:n-1]
	} else {
		for j := n - 1; j >= 0; j-- {
			if s.choices[i].devices[j] == dev {
				s.choices[i].devices = append(s.choices[i].devices[:j], s.choices[i].devices[j+1:]...)
				break
			}
		}
	}
}

func (s *search) constraintKeys(request string, dev *deviceInfo) ([]constraintHit, bool) {
	var hits []constraintHit
	for ci := range s.claim.constraints {
		con := &s.claim.constraints[ci]
		if !con.requests[request] {
			continue
		}
		v, ok, err := lookupValue(dev.attrs, dev.capacity, con.attr)
		if err != nil || !ok {
			return nil, false
		}
		hits = append(hits, constraintHit{ci: ci, key: v.key(), match: con.match})
	}
	return hits, true
}

func (s *search) hitsAllowed(hits []constraintHit) bool {
	for _, hit := range hits {
		st := &s.constraints[hit.ci]
		if hit.match {
			if st.matchCount > 0 && st.matchKey != hit.key {
				return false
			}
			continue
		}
		if st.distinct[hit.key] > 0 {
			return false
		}
	}
	return true
}

func (s *search) applyHits(hits []constraintHit) {
	for _, hit := range hits {
		st := &s.constraints[hit.ci]
		if hit.match {
			if st.matchCount == 0 {
				st.matchKey = hit.key
			}
			st.matchCount++
			continue
		}
		st.distinct[hit.key]++
	}
}

func (s *search) undoHits(hits []constraintHit) {
	for _, hit := range hits {
		st := &s.constraints[hit.ci]
		if hit.match {
			if st.matchCount > 0 {
				st.matchCount--
			}
			if st.matchCount == 0 {
				st.matchKey = ""
			}
			continue
		}
		if st.distinct[hit.key] <= 1 {
			delete(st.distinct, hit.key)
		} else {
			st.distinct[hit.key]--
		}
	}
}

func (s *search) complete() {
	if s.done {
		return
	}
	if !s.constraintsSatisfied() {
		return
	}

	fragmentation := 0
	var fragmented []counterKey
	for _, ck := range s.inv.counterOrder {
		ci := s.inv.counters[ck]
		rem := s.remaining[ck]
		if rem > 0 && rem < ci.capacity {
			fragmentation++
			fragmented = append(fragmented, ck)
		}
	}

	sc := score{
		altRanks:      make([]int, len(s.claim.requests)),
		fragmentation: fragmentation,
		refs:          make([][]DeviceRef, len(s.claim.requests)),
		node:          s.inv.name,
	}
	for i := range s.claim.requests {
		sc.altRanks[i] = -1
		if s.claim.requests[i].firstAvailable {
			sc.altRanks[i] = s.choices[i].altIndex
		}
		refs := make([]DeviceRef, 0, len(s.choices[i].devices))
		for _, dev := range s.choices[i].devices {
			ref := dev.ref
			ref.Node = ""
			refs = append(refs, ref)
		}
		sort.Slice(refs, func(a, b int) bool { return deviceRefLess(refs[a], refs[b]) })
		sc.refs[i] = refs
	}

	if s.best != nil && !sc.less(s.best.score) {
		return
	}

	sol := &solution{
		score:      sc,
		node:       s.inv.name,
		choices:    make([]choice, len(s.choices)),
		remaining:  make(map[counterKey]int64, len(s.remaining)),
		fragmented: append([]counterKey(nil), fragmented...),
	}
	for i, ch := range s.choices {
		sol.choices[i] = choice{
			altIndex: ch.altIndex,
			altName:  ch.altName,
			devices:  append([]*deviceInfo(nil), ch.devices...),
		}
	}
	for key, amount := range s.remaining {
		sol.remaining[key] = amount
	}
	s.best = sol
	// Fragmentation cannot be negative. Because candidates are explored in
	// lexicographic order and FirstAvailable alternatives are exhausted in
	// preference order, the first zero-fragmentation solution is optimal.
	if fragmentation == 0 {
		s.done = true
	}
}

func (s *search) constraintsSatisfied() bool {
	for ci := range s.claim.constraints {
		con := &s.claim.constraints[ci]
		seen := make(map[string]bool)
		matchKey := ""
		haveMatch := false
		for i := range s.claim.requests {
			req := &s.claim.requests[i]
			if !con.requests[req.name] {
				continue
			}
			for _, dev := range s.choices[i].devices {
				v, ok, err := lookupValue(dev.attrs, dev.capacity, con.attr)
				if err != nil || !ok {
					return false
				}
				key := v.key()
				if con.match {
					if !haveMatch {
						matchKey, haveMatch = key, true
					} else if matchKey != key {
						return false
					}
					continue
				}
				if seen[key] {
					return false
				}
				seen[key] = true
			}
		}
	}
	return true
}
