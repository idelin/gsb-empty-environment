// Package specdecode implements tree-based speculative decoding verification
// (SpecInfer / Leviathan style) and precise KV-cache compaction with zero
// third-party dependencies.
//
// The package covers the four mechanisms required for mathematically exact
// speculative decoding:
//
//   - Draft token tree validation, canonical flattening, K x K ancestor causal
//     attention masks and depth-based RoPE position ids.
//   - Strictly unbiased multi-branch tree rejection sampling with iteratively
//     corrected residual distributions, in both greedy (T == 0) and stochastic
//     (T > 0) modes, with an injectable deterministic random source.
//   - KV-cache tree writes, overlap-safe accepted-path compaction plans and
//     rejected-branch / physical-block reclamation.
package specdecode

import (
	"errors"
	"fmt"
)

// DraftTree is an arbitrary rooted tree of draft candidate tokens.
//
// Parent indices refer to the original node order supplied to NewDraftTree.
// A root node has Parent == -1. NewDraftTree validates the topology and stores
// a canonical depth-first preorder flattening in FlatOrder.
type DraftTree struct {
	tokens      []int
	parents     []int
	order       []int // canonical preorder flattening (original indices)
	canonical   []int // canonical index of every original node
	children    [][]int
	parentCanon []int
	depth       []int
	ancestors   [][]int
	mask        [][]bool
}

// NewDraftTree validates an arbitrary draft tree and builds its canonical
// flattening. parents[i] is the original index of the parent of node i, or -1
// for a root. tokens[i] is the proposed vocabulary id of node i.
func NewDraftTree(tokens []int, parents []int) (*DraftTree, error) {
	k := len(tokens)
	if k == 0 {
		return nil, errors.New("specdecode: empty draft tree")
	}
	if len(parents) != k {
		return nil, fmt.Errorf("specdecode: got %d tokens but %d parents", k, len(parents))
	}

	adj := make([][]int, k)
	roots := 0
	for i, p := range parents {
		if p == -1 {
			roots++
			continue
		}
		if p < 0 || p >= k {
			return nil, fmt.Errorf("specdecode: node %d has parent index %d out of range", i, p)
		}
		if p == i {
			return nil, fmt.Errorf("specdecode: node %d cannot be its own parent", i)
		}
		adj[p] = append(adj[p], i)
	}
	if roots == 0 {
		return nil, errors.New("specdecode: tree has no root (no node with parent -1)")
	}
	if roots > 1 {
		return nil, fmt.Errorf("specdecode: tree has %d roots, expected exactly one", roots)
	}

	// Iterative depth-first preorder; a valid tree visits every node once.
	order := make([]int, 0, k)
	stack := make([]int, 0, k)
	for i := range parents {
		if parents[i] == -1 {
			stack = append(stack, i)
			break
		}
	}
	for len(stack) > 0 {
		n := stack[len(stack)-1]
		stack = stack[:len(stack)-1]
		order = append(order, n)
		kids := adj[n]
		for idx := len(kids) - 1; idx >= 0; idx-- {
			stack = append(stack, kids[idx])
		}
	}
	if len(order) != k {
		return nil, errors.New("specdecode: nodes form a cycle or are disconnected from the root")
	}

	canonical := make([]int, k)
	for ci, oi := range order {
		canonical[oi] = ci
	}

	children := make([][]int, k)
	parentCanon := make([]int, k)
	depth := make([]int, k)
	for ci, oi := range order {
		p := parents[oi]
		if p == -1 {
			parentCanon[ci] = -1
			depth[ci] = 0
			continue
		}
		pc := canonical[p]
		parentCanon[ci] = pc
		children[pc] = append(children[pc], ci)
		depth[ci] = depth[pc] + 1
	}

	ancestors := make([][]int, k)
	mask := make([][]bool, k)
	for i := range mask {
		mask[i] = make([]bool, k)
	}
	for ci := 0; ci < k; ci++ {
		// mask[j][i] == true means flattened node j attends to node i.
		row := mask[ci]
		path := make([]int, 0, depth[ci]+1)
		for a := ci; a != -1; a = parentCanon[a] {
			row[a] = true
			path = append(path, a)
		}
		// Reverse so the ancestor path runs from the root to the node itself.
		for left, right := 0, len(path)-1; left < right; left, right = left+1, right-1 {
			path[left], path[right] = path[right], path[left]
		}
		ancestors[ci] = path
	}

	flatTokens := make([]int, k)
	flatParents := make([]int, k)
	for ci, oi := range order {
		flatTokens[ci] = tokens[oi]
		flatParents[ci] = parentCanon[ci]
	}

	return &DraftTree{
		tokens:      flatTokens,
		parents:     flatParents,
		order:       append([]int(nil), order...),
		canonical:   canonical,
		children:    children,
		parentCanon: parentCanon,
		depth:       depth,
		ancestors:   ancestors,
		mask:        mask,
	}, nil
}

// Len returns the number of draft nodes K.
func (t *DraftTree) Len() int { return len(t.tokens) }

// FlatOrder returns the canonical preorder flattening as original node indices.
func (t *DraftTree) FlatOrder() []int { return append([]int(nil), t.order...) }

// CanonicalIndex maps an original node index to its flattened position.
func (t *DraftTree) CanonicalIndex(original int) int {
	if original < 0 || original >= len(t.canonical) {
		panic(fmt.Sprintf("specdecode: original node index %d out of range", original))
	}
	return t.canonical[original]
}

// OriginalIndex returns the original index of a flattened position.
func (t *DraftTree) OriginalIndex(flat int) int {
	if flat < 0 || flat >= len(t.order) {
		panic(fmt.Sprintf("specdecode: flat node index %d out of range", flat))
	}
	return t.order[flat]
}

// Tokens returns the flattened candidate tokens in canonical order.
func (t *DraftTree) Tokens() []int { return append([]int(nil), t.tokens...) }

// Parents returns flattened parent indices (-1 for the root).
func (t *DraftTree) Parents() []int { return append([]int(nil), t.parents...) }

// Depth returns depth(j): the root has depth 0, its children depth 1, and so on.
func (t *DraftTree) Depth(flat int) int {
	if flat < 0 || flat >= len(t.depth) {
		panic(fmt.Sprintf("specdecode: flat node index %d out of range", flat))
	}
	return t.depth[flat]
}

// MaxDepth returns the largest node depth in the tree.
func (t *DraftTree) MaxDepth() int {
	max := 0
	for _, d := range t.depth {
		if d > max {
			max = d
		}
	}
	return max
}

// Children returns the flattened child indices of node flat.
func (t *DraftTree) Children(flat int) []int {
	if flat < 0 || flat >= len(t.children) {
		panic(fmt.Sprintf("specdecode: flat node index %d out of range", flat))
	}
	return append([]int(nil), t.children[flat]...)
}

// Ancestors returns the root-to-node ancestor path (inclusive) of flat node j.
func (t *DraftTree) Ancestors(flat int) []int {
	if flat < 0 || flat >= len(t.ancestors) {
		panic(fmt.Sprintf("specdecode: flat node index %d out of range", flat))
	}
	return append([]int(nil), t.ancestors[flat]...)
}

// IsAncestor reports whether node a is an ancestor of node d (a node counts as
// its own ancestor).
func (t *DraftTree) IsAncestor(a, d int) bool {
	if a < 0 || d < 0 || a >= t.Len() || d >= t.Len() {
		return false
	}
	return t.mask[d][a]
}

// CausalMask returns the K x K ancestor causal attention mask.
// mask[j][i] is true exactly when flattened node j may attend to flattened
// node i, i.e. i is j itself or an ancestor of j. The returned matrix is an
// independent copy.
func (t *DraftTree) CausalMask() [][]bool {
	k := t.Len()
	out := make([][]bool, k)
	for j := range out {
		out[j] = append([]bool(nil), t.mask[j]...)
	}
	return out
}

// PositionIDs returns the RoPE position id of every flattened node:
// prefixLen + depth(j), never the flattened array index.
func (t *DraftTree) PositionIDs(prefixLen int) []int {
	if prefixLen < 0 {
		panic(fmt.Sprintf("specdecode: negative prefix length %d", prefixLen))
	}
	out := make([]int, t.Len())
	for j, d := range t.depth {
		out[j] = prefixLen + d
	}
	return out
}
