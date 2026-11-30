package crush

import "fmt"

// Place computes a default host-failure-domain placement.  count means
// replicas for FirstN and shards for Indep.
func (c *Cluster) Place(pgID, count int, mode Mode) ([]int, error) {
	return c.PlaceWithDomain(pgID, count, mode, TypeHost)
}

// PlacePG is an alias for Place, using PG terminology directly.
func (c *Cluster) PlacePG(pgID, count int, mode Mode) ([]int, error) {
	return c.Place(pgID, count, mode)
}

// PlaceWithDomain is Place with an explicit failure domain.
func (c *Cluster) PlaceWithDomain(pgID, count int, mode Mode, failureDomain NodeType) ([]int, error) {
	if mode != FirstN && mode != Indep {
		return nil, fmt.Errorf("%w: bad mode", ErrInvalidRule)
	}
	if count < 0 {
		return nil, fmt.Errorf("%w: negative count", ErrInvalidRule)
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	if len(c.roots) == 0 {
		return nil, fmt.Errorf("%w: no root", ErrNotFound)
	}
	rule := NewRule(0, "default", count,
		Take(c.roots[0].ID),
		Step{Op: OpChooseLeaf, Type: failureDomain, Count: 0, Mode: mode},
		Emit(),
	)
	return c.placeRuleLocked(uint32(pgID), count, rule)
}

// PlacePGWithDomain is an alias for PlaceWithDomain.
func (c *Cluster) PlacePGWithDomain(pgID, count int, mode Mode, failureDomain NodeType) ([]int, error) {
	return c.PlaceWithDomain(pgID, count, mode, failureDomain)
}

// PlaceFirstN is the replicated placement convenience method.
func (c *Cluster) PlaceFirstN(pgID, replicas int) ([]int, error) {
	return c.Place(pgID, replicas, FirstN)
}

// PlaceIndep is the erasure-code placement convenience method.
func (c *Cluster) PlaceIndep(pgID, shards int) ([]int, error) {
	return c.Place(pgID, shards, Indep)
}

// PlaceRule executes an explicit rule.  If count is positive it overrides
// rule.Size; otherwise the rule's Size is used.
//
// FirstN returns an error wrapping ErrInsufficient if fewer than count items
// can be selected; the returned slice is the compact prefix that was placed.
// Indep always returns exactly count entries, using ItemNone for failed shards,
// and therefore does not treat a partial failure as an execution error.
func (c *Cluster) PlaceRule(pgID, count int, rule Rule) ([]int, error) {
	if err := rule.Validate(); err != nil {
		return nil, err
	}
	if count < 0 {
		return nil, fmt.Errorf("%w: negative count", ErrInvalidRule)
	}
	if count == 0 {
		count = rule.Size
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.placeRuleLocked(uint32(pgID), count, rule)
}

func (c *Cluster) placeRuleLocked(x uint32, count int, rule Rule) ([]int, error) {
	if count == 0 {
		return []int{}, nil
	}
	if len(c.roots) == 0 {
		return nil, fmt.Errorf("%w: no root", ErrNotFound)
	}

	var current []*Node
	var result []int
	for _, step := range rule.Steps {
		switch step.Op {
		case OpTake:
			node, err := c.takeLocked(step)
			if err != nil {
				return nil, err
			}
			current = []*Node{node}

		case OpChoose:
			n := step.Count
			if n == 0 {
				n = count
			}
			chosen := c.chooseNodesLocked(current, n, step.Type, x, step.Mode)
			if step.Mode == FirstN && len(chosen) < n {
				result = nodeIDs(chosen)
				return result, fmt.Errorf("%w: choose %s wanted %d got %d",
					ErrInsufficient, step.Type, n, len(chosen))
			}
			current = chosen

		case OpChooseLeaf:
			n := step.Count
			if n == 0 {
				n = count
			}
			leaves, err := c.chooseLeavesLocked(current, n, step.Type, x, step.Mode)
			if err != nil {
				return nil, err
			}
			result = leaves
			current = idsToNodesLocked(c, leaves)
			if step.Mode == FirstN && len(leaves) < n {
				return leaves, fmt.Errorf("%w: chooseleaf %s wanted %d got %d",
					ErrInsufficient, step.Type, n, len(leaves))
			}

		case OpEmit:
			if result == nil {
				result = nodeIDs(current)
			}
			return result, nil
		}
	}
	if result == nil {
		result = nodeIDs(current)
	}
	return result, nil
}

func (c *Cluster) takeLocked(step Step) (*Node, error) {
	if step.Type != "" {
		if step.Type == TypeRoot {
			if len(c.roots) == 0 {
				return nil, fmt.Errorf("%w: no root", ErrNotFound)
			}
			return c.roots[0], nil
		}
		if node := c.firstTypeLocked(c.roots, step.Type); node != nil {
			return node, nil
		}
		return nil, fmt.Errorf("%w: type %s", ErrNotFound, step.Type)
	}
	node, ok := c.nodes[step.Item]
	if !ok {
		return nil, fmt.Errorf("%w: item %d", ErrNotFound, step.Item)
	}
	if node.IsLeaf() {
		return nil, fmt.Errorf("%w: take target %d is a leaf", ErrInvalidNode, step.Item)
	}
	return node, nil
}

func (c *Cluster) firstTypeLocked(nodes []*Node, typ NodeType) *Node {
	for _, node := range nodes {
		if node.Type == typ {
			return node
		}
		if found := c.firstTypeLocked(node.children, typ); found != nil {
			return found
		}
	}
	return nil
}

// chooseNodesLocked selects exact-type nodes below the current working set.
// firstn returns a compact prefix; indep preserves slot positions with nil for
// failed slots.
func (c *Cluster) chooseNodesLocked(roots []*Node, count int, typ NodeType, x uint32, mode Mode) []*Node {
	if mode == Indep {
		return c.chooseIndepNodesLocked(roots, count, typ, x)
	}
	candidates := c.collectTypeLocked(roots, typ)
	out := make([]*Node, 0, count)
	selected := make(map[int]struct{}, count)
	for rep := 0; rep < count; rep++ {
		node := chooseCandidate(candidates, x, rep, selected, c.retry)
		if node == nil {
			break
		}
		out = append(out, node)
		selected[node.ID] = struct{}{}
	}
	return out
}

// chooseIndepNodesLocked applies the same canonical-slot rule as chooseleaf:
// declared weights determine a topology-stable assignment, while replacements
// use only actual in/positive-weight candidates.
func (c *Cluster) chooseIndepNodesLocked(roots []*Node, count int, typ NodeType, x uint32) []*Node {
	candidates := c.collectDeclaredTypeLocked(roots, typ)
	canonical := make([]*Node, count)
	canonicalIDs := make(map[int]struct{}, count)
	selected := make(map[int]struct{}, count)
	for rep := 0; rep < count; rep++ {
		eligible := make([]*Node, 0, len(candidates))
		for _, node := range candidates {
			if _, used := selected[node.ID]; used {
				continue
			}
			eligible = append(eligible, node)
		}
		node := straw2ChooseDeclared(eligible, x, rep)
		if node == nil {
			continue
		}
		canonical[rep] = node
		selected[node.ID] = struct{}{}
		canonicalIDs[node.ID] = struct{}{}
	}

	out := make([]*Node, count)
	replacementIDs := make(map[int]struct{}, count)
	for rep := 0; rep < count; rep++ {
		node := canonical[rep]
		if node != nil && !node.Out() && node.Weight() > 0 {
			out[rep] = node
			continue
		}
		replacement := chooseIndepNodeReplacement(candidates, canonicalIDs, replacementIDs, x, rep)
		if replacement == nil {
			continue
		}
		out[rep] = replacement
		replacementIDs[replacement.ID] = struct{}{}
	}
	return out
}

func chooseIndepNodeReplacement(candidates []*Node, canonicalIDs, replacementIDs map[int]struct{}, x uint32, rep int) *Node {
	eligible := make([]*Node, 0, len(candidates))
	for _, node := range candidates {
		if node.Out() || node.Weight() == 0 {
			continue
		}
		if _, reserved := canonicalIDs[node.ID]; reserved {
			continue
		}
		if _, used := replacementIDs[node.ID]; used {
			continue
		}
		eligible = append(eligible, node)
	}
	return straw2ChooseCandidates(eligible, x, rep, nil)
}

func (c *Cluster) collectTypeLocked(roots []*Node, typ NodeType) []*Node {
	seen := make(map[int]struct{})
	out := make([]*Node, 0)
	var walk func(*Node)
	walk = func(node *Node) {
		if node == nil {
			return
		}
		if _, ok := seen[node.ID]; ok {
			return
		}
		seen[node.ID] = struct{}{}
		if node.Type == typ && node.Weight() > 0 {
			out = append(out, node)
		}
		for _, child := range node.children {
			walk(child)
		}
	}
	for _, root := range roots {
		walk(root)
	}
	return out
}

func (c *Cluster) collectDeclaredTypeLocked(roots []*Node, typ NodeType) []*Node {
	seen := make(map[int]struct{})
	out := make([]*Node, 0)
	var walk func(*Node)
	walk = func(node *Node) {
		if node == nil {
			return
		}
		if _, ok := seen[node.ID]; ok {
			return
		}
		seen[node.ID] = struct{}{}
		if node.Type == typ && declaredWeightOf(node) > 0 {
			out = append(out, node)
		}
		for _, child := range node.children {
			walk(child)
		}
	}
	for _, root := range roots {
		walk(root)
	}
	return out
}

func chooseCandidate(candidates []*Node, x uint32, baseRetry int, selected map[int]struct{}, policy RetryPolicy) *Node {
	if len(candidates) == 0 {
		return nil
	}
	localFail := 0
	for attempt := 0; attempt < policy.TotalTries; attempt++ {
		retry := baseRetry + attempt
		if localFail >= policy.LocalTries {
			retry += localFail - policy.LocalTries + 1
		}
		// Do not exclude collisions up front: a collision is exactly what
		// must consume a retry and redraw with a new r value.
		node := straw2ChooseCandidates(candidates, x, retry, nil)
		if node == nil {
			// Every positive-weight candidate has already been selected.
			return nil
		}
		if _, collision := selected[node.ID]; !collision {
			return node
		}
		localFail++
	}
	return nil
}

func straw2ChooseCandidates(candidates []*Node, x uint32, retry int, excluded map[int]struct{}) *Node {
	var best *Node
	var bestScore uint64
	var bestWeight uint64
	for _, node := range candidates {
		if node.Out() {
			continue
		}
		weight := node.Weight()
		if weight == 0 {
			continue
		}
		if excluded != nil {
			if _, skip := excluded[node.ID]; skip {
				continue
			}
		}
		score := Straw2Score(x, node.ID, retry)
		if best == nil || fractionLess(score, weight, bestScore, bestWeight) ||
			(!fractionLess(bestScore, bestWeight, score, weight) && node.ID < best.ID) {
			best = node
			bestScore = score
			bestWeight = weight
		}
	}
	return best
}

// chooseLeavesLocked implements chooseleaf.  Candidate leaves are drawn with
// straw2 using their device weights; a draw whose leaf or failure-domain
// ancestor is already used incurs a retry.  When collisions are tight (for
// example exactly N hosts remain for N replicas), the final fallback draws only
// from still-eligible leaves.  That fallback is the backtrack-and-reselect
// behavior required when a previously chosen host/rack has no usable leaf.
func (c *Cluster) chooseLeavesLocked(roots []*Node, count int, failureDomain NodeType, x uint32, mode Mode) ([]int, error) {
	if failureDomain == "" {
		return nil, fmt.Errorf("%w: empty failure domain", ErrInvalidRule)
	}

	if mode == Indep {
		return c.chooseIndepLeavesLocked(roots, count, failureDomain, x), nil
	}

	leaves := c.collectLeavesLocked(roots, failureDomain)
	selected := make(map[int]struct{}, count)
	domains := make(map[int]struct{}, count)
	out := make([]int, 0, count)
	for rep := 0; rep < count; rep++ {
		leaf := chooseLeafCandidate(leaves, failureDomain, x, rep, selected, domains, c.retry)
		if leaf == nil {
			break
		}
		out = append(out, leaf.ID)
		selected[leaf.ID] = struct{}{}
		domains[leafDomainKey(leaf, failureDomain)] = struct{}{}
	}
	return out, nil
}

// chooseIndepLeavesLocked gives every erasure shard a stable slot.  It first
// computes a canonical assignment using declared weights, deliberately ignoring
// administrative out flags.  A later outage can therefore only invalidate the
// canonical leaf of the shard that chose it.  Replacements are restricted to
// that shard's own domain or to domains not reserved by any other shard, so no
// other shard can move.
func (c *Cluster) chooseIndepLeavesLocked(roots []*Node, count int, failureDomain NodeType, x uint32) []int {
	leaves := c.collectDeclaredLeavesLocked(roots, failureDomain)
	canonical := make([]*Node, count)
	canonicalIDs := make(map[int]struct{}, count)
	canonicalDomains := make(map[int]struct{}, count)
	selected := make(map[int]struct{}, count)

	for rep := 0; rep < count; rep++ {
		eligible := make([]*Node, 0, len(leaves))
		for _, leaf := range leaves {
			if _, used := selected[leaf.ID]; used {
				continue
			}
			domainNode := leaf.Ancestor(failureDomain)
			if domainNode == nil {
				continue
			}
			if _, used := canonicalDomains[domainNode.ID]; used {
				continue
			}
			eligible = append(eligible, leaf)
		}
		leaf := straw2ChooseDeclared(eligible, x, rep)
		if leaf == nil {
			continue
		}
		canonical[rep] = leaf
		selected[leaf.ID] = struct{}{}
		canonicalIDs[leaf.ID] = struct{}{}
		canonicalDomains[leaf.Ancestor(failureDomain).ID] = struct{}{}
	}

	out := make([]int, count)
	replacementDomains := make(map[int]struct{}, count)
	for rep := 0; rep < count; rep++ {
		out[rep] = ItemNone
		leaf := canonical[rep]
		if leaf != nil && !leaf.Out() && leaf.Weight() > 0 {
			out[rep] = leaf.ID
			continue
		}

		ownDomain := 0
		hasOwnDomain := false
		if leaf != nil {
			if domainNode := leaf.Ancestor(failureDomain); domainNode != nil {
				ownDomain = domainNode.ID
				hasOwnDomain = true
			}
		}
		replacement := chooseIndepReplacement(
			leaves, failureDomain, x, rep,
			canonicalIDs, canonicalDomains, replacementDomains,
			ownDomain, hasOwnDomain,
		)
		if replacement == nil {
			continue
		}
		out[rep] = replacement.ID
		domainNode := replacement.Ancestor(failureDomain)
		replacementDomains[domainNode.ID] = struct{}{}
	}
	return out
}

func chooseIndepReplacement(leaves []*Node, domain NodeType, x uint32, rep int, canonicalIDs, canonicalDomains, replacementDomains map[int]struct{}, ownDomain int, hasOwnDomain bool) *Node {
	eligible := make([]*Node, 0, len(leaves))
	for _, leaf := range leaves {
		if leaf.Out() || leaf.Weight() == 0 {
			continue
		}
		if _, reserved := canonicalIDs[leaf.ID]; reserved {
			continue
		}
		domainNode := leaf.Ancestor(domain)
		if domainNode == nil {
			continue
		}
		if _, used := replacementDomains[domainNode.ID]; used {
			continue
		}
		_, reservedDomain := canonicalDomains[domainNode.ID]
		if reservedDomain && (!hasOwnDomain || domainNode.ID != ownDomain) {
			continue
		}
		eligible = append(eligible, leaf)
	}
	return straw2ChooseCandidates(eligible, x, rep, nil)
}

func (c *Cluster) collectLeavesLocked(roots []*Node, domain NodeType) []*Node {
	seen := make(map[int]struct{})
	leaves := make([]*Node, 0)
	var walk func(*Node)
	walk = func(node *Node) {
		if node == nil || node.Out() || node.Weight() == 0 {
			return
		}
		if _, ok := seen[node.ID]; ok {
			return
		}
		seen[node.ID] = struct{}{}
		if node.IsLeaf() {
			if node.Ancestor(domain) != nil {
				leaves = append(leaves, node)
			}
			return
		}
		for _, child := range node.children {
			walk(child)
		}
	}
	for _, root := range roots {
		walk(root)
	}
	return leaves
}

func (c *Cluster) collectDeclaredLeavesLocked(roots []*Node, domain NodeType) []*Node {
	seen := make(map[int]struct{})
	leaves := make([]*Node, 0)
	var walk func(*Node)
	walk = func(node *Node) {
		if node == nil {
			return
		}
		if _, ok := seen[node.ID]; ok {
			return
		}
		seen[node.ID] = struct{}{}
		if node.IsLeaf() {
			if node.stable > 0 && node.Ancestor(domain) != nil {
				leaves = append(leaves, node)
			}
			return
		}
		for _, child := range node.children {
			walk(child)
		}
	}
	for _, root := range roots {
		walk(root)
	}
	return leaves
}

// straw2ChooseDeclared uses the configured device weight and intentionally
// ignores out flags.  It is used only for the canonical indep slot assignment.
func straw2ChooseDeclared(candidates []*Node, x uint32, retry int) *Node {
	var best *Node
	var bestScore uint64
	var bestWeight uint64
	for _, node := range candidates {
		weight := declaredWeightOf(node)
		if weight == 0 {
			continue
		}
		score := Straw2Score(x, node.ID, retry)
		if best == nil || fractionLess(score, weight, bestScore, bestWeight) ||
			(!fractionLess(bestScore, bestWeight, score, weight) && node.ID < best.ID) {
			best = node
			bestScore = score
			bestWeight = weight
		}
	}
	return best
}

// declaredWeightOf is the canonical subtree weight used by indep slot
// assignments.  It ignores administrative out flags and uses each leaf's last
// non-zero configured weight, so both SetOut(true) and SetWeight(0) invalidate
// only the slot that selected that leaf.  Buckets sum their descendants.
func declaredWeightOf(node *Node) uint64 {
	if node == nil {
		return 0
	}
	if node.IsLeaf() {
		return uint64(node.stable)
	}
	var total uint64
	for _, child := range node.children {
		childTotal := declaredWeightOf(child)
		if ^uint64(0)-total < childTotal {
			return ^uint64(0)
		}
		total += childTotal
	}
	return total
}

func chooseLeafCandidate(leaves []*Node, domain NodeType, x uint32, baseRetry int, selected, usedDomains map[int]struct{}, policy RetryPolicy) *Node {
	localFail := 0
	for attempt := 0; attempt < policy.TotalTries; attempt++ {
		retry := baseRetry + attempt
		if localFail >= policy.LocalTries {
			retry += localFail - policy.LocalTries + 1
		}
		leaf := straw2ChooseCandidates(leaves, x, retry, nil)
		if leaf == nil {
			return nil
		}
		if !leafEligible(leaf, domain, selected, usedDomains) {
			localFail++
			continue
		}
		return leaf
	}

	// Local retries were exhausted.  This is the fallback redraw over only
	// leaves that can still satisfy uniqueness, which prevents a tight but
	// valid topology from failing because all random draws hit used domains.
	eligible := make([]*Node, 0, len(leaves))
	for _, leaf := range leaves {
		if leafEligible(leaf, domain, selected, usedDomains) {
			eligible = append(eligible, leaf)
		}
	}
	return straw2ChooseCandidates(eligible, x, baseRetry+policy.TotalTries, nil)
}

func leafEligible(leaf *Node, domain NodeType, selected, usedDomains map[int]struct{}) bool {
	if leaf == nil || leaf.Out() || leaf.Weight() == 0 {
		return false
	}
	if _, collision := selected[leaf.ID]; collision {
		return false
	}
	domainNode := leaf.Ancestor(domain)
	if domainNode == nil {
		return false
	}
	_, used := usedDomains[domainNode.ID]
	return !used
}

func leafDomainKey(leaf *Node, domain NodeType) int {
	if node := leaf.Ancestor(domain); node != nil {
		return node.ID
	}
	return leaf.ID
}

func nodeIDs(nodes []*Node) []int {
	out := make([]int, len(nodes))
	for i, node := range nodes {
		if node == nil {
			out[i] = ItemNone
		} else {
			out[i] = node.ID
		}
	}
	return out
}

func idsToNodesLocked(c *Cluster, ids []int) []*Node {
	out := make([]*Node, len(ids))
	for i, id := range ids {
		if id == ItemNone {
			continue
		}
		if node, ok := c.nodes[id]; ok {
			out[i] = node
		}
	}
	return out
}
