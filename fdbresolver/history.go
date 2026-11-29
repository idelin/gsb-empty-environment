package fdbresolver

import (
	"bytes"
	"errors"
	"math/rand"
)

// DefaultWindow is the FoundationDB default retained version window, matching
// roughly five seconds of one-microsecond version increments.
const DefaultWindow = 5_000_000

var (
	// ErrEmptyKey is returned when a range boundary is nil or empty.
	ErrEmptyKey = errors.New("fdbresolver: empty range key")
	// ErrInvalidRange is returned when begin >= end for a [begin, end) range.
	ErrInvalidRange = errors.New("fdbresolver: invalid range, require begin < end")
	// ErrInvalidVersion is returned when a non-positive commit version is used.
	ErrInvalidVersion = errors.New("fdbresolver: commit version must be positive")
)

// historyNode is a randomized treap node keyed by range start boundaries.
// node.value is the maximum commit version that wrote the partition
// [key, next-key); zero means the partition has no live write. subMax caches
// the maximum value in the subtree so range queries run in O(log n).
//
// Range max-updates are applied recursively along BST boundaries rather than
// with subtree lazy tags: a subtree spans many independent partitions, so a
// lazy tag pushed through a split/merge would leak a version into partitions
// the original write never covered.
type historyNode struct {
	key      []byte
	value    uint64
	subMax   uint64
	priority uint64
	left     *historyNode
	right    *historyNode
}

func pull(n *historyNode) {
	n.subMax = n.value
	if n.left != nil && n.left.subMax > n.subMax {
		n.subMax = n.left.subMax
	}
	if n.right != nil && n.right.subMax > n.subMax {
		n.subMax = n.right.subMax
	}
}

// split partitions t into keys less than key and keys greater than or equal
// to key.
func split(t *historyNode, key []byte) (left, right *historyNode) {
	if t == nil {
		return nil, nil
	}
	if bytes.Compare(t.key, key) < 0 {
		t.right, right = split(t.right, key)
		pull(t)
		return t, right
	}
	left, t.left = split(t.left, key)
	pull(t)
	return left, t
}

func merge(left, right *historyNode) *historyNode {
	if left == nil {
		return right
	}
	if right == nil {
		return left
	}
	if left.priority > right.priority {
		left.right = merge(left.right, right)
		pull(left)
		return left
	}
	right.left = merge(left, right.left)
	pull(right)
	return right
}

// floorValue returns the value of the partition currently containing key,
// i.e. the node with the greatest key <= key (zero when none exists).
func floorValue(t *historyNode, key []byte) uint64 {
	var best uint64
	for t != nil {
		cmp := bytes.Compare(t.key, key)
		if cmp <= 0 {
			best = t.value
			t = t.right
		} else {
			t = t.left
		}
	}
	return best
}

// ensureBoundary inserts key as a partition boundary when absent. A newly
// created boundary inherits the version of the partition it splits, so the
// materialized range->version mapping never changes merely because a boundary
// was added. It returns the new root, the owning node and whether a node was
// created. The node pointer stays valid across rotations because rotations
// only relink child pointers.
func ensureBoundary(root *historyNode, key []byte) (*historyNode, *historyNode, bool) {
	inherited := floorValue(root, key)
	left, right := split(root, key)
	mid, rest := split(right, nextBytes(key))
	inserted := false
	if mid == nil {
		node := &historyNode{
			key:      append([]byte(nil), key...),
			value:    inherited,
			priority: rand.Uint64(),
		}
		node.subMax = node.value
		mid = node
		inserted = true
	}
	return merge(merge(left, mid), rest), mid, inserted
}

// applyMaxToSubtree raises every partition value in an isolated interval
// subtree. The caller has split the treap so this subtree contains exactly
// the boundary keys in the target half-open range, making pruning unneeded.
func applyMaxToSubtree(n *historyNode, version uint64) {
	if n == nil {
		return
	}
	if version > n.value {
		n.value = version
	}
	applyMaxToSubtree(n.left, version)
	applyMaxToSubtree(n.right, version)
	pull(n)
}

// maxInSubtree returns the maximum value in an isolated interval subtree.
func maxInSubtree(n *historyNode) uint64 {
	if n == nil {
		return 0
	}
	return n.subMax
}

// nextBytes returns the smallest distinct byte string strictly greater than
// b. Appending a zero byte works for every byte sequence, including nil.
func nextBytes(b []byte) []byte {
	out := make([]byte, len(b)+1)
	copy(out, b)
	return out
}

// IntervalHistory stores, over a partitioned byte-ordered key space, the
// highest commit version that wrote every partition.
type IntervalHistory struct {
	root *historyNode
	size int
}

// NewIntervalHistory creates an empty range history.
func NewIntervalHistory() *IntervalHistory {
	return &IntervalHistory{}
}

// Len returns the number of live partition boundaries.
func (h *IntervalHistory) Len() int {
	return h.size
}

func validateRange(begin, end []byte) error {
	if len(begin) == 0 || len(end) == 0 {
		return ErrEmptyKey
	}
	if bytes.Compare(begin, end) >= 0 {
		return ErrInvalidRange
	}
	return nil
}

// AddRange records that every key in [begin, end) was written at
// commitVersion. Overlapping historical writes retain the highest version.
func (h *IntervalHistory) AddRange(begin, end []byte, commitVersion uint64) error {
	if commitVersion == 0 {
		return ErrInvalidVersion
	}
	if err := validateRange(begin, end); err != nil {
		return err
	}
	var beginNode *historyNode
	var inserted bool
	h.root, beginNode, inserted = ensureBoundary(h.root, begin)
	if inserted {
		h.size++
	}
	var endNode *historyNode
	h.root, endNode, inserted = ensureBoundary(h.root, end)
	if inserted {
		h.size++
	}

	// Isolate exactly the boundary keys in [begin, end). The end boundary is
	// never part of the middle subtree, so its partition cannot be updated.
	left, rest := split(h.root, beginNode.key)
	mid, right := split(rest, endNode.key)
	applyMaxToSubtree(mid, commitVersion)
	h.root = merge(merge(left, mid), right)
	return nil
}

// MaxVersion returns the highest commit version that wrote any key in
// [begin, end). It returns zero when the interval has no recorded write.
func (h *IntervalHistory) MaxVersion(begin, end []byte) (uint64, error) {
	if err := validateRange(begin, end); err != nil {
		return 0, err
	}
	var beginNode *historyNode
	var inserted bool
	h.root, beginNode, inserted = ensureBoundary(h.root, begin)
	if inserted {
		h.size++
	}
	var endNode *historyNode
	h.root, endNode, inserted = ensureBoundary(h.root, end)
	if inserted {
		h.size++
	}

	left, rest := split(h.root, beginNode.key)
	mid, right := split(rest, endNode.key)
	result := maxInSubtree(mid)
	h.root = merge(merge(left, mid), right)
	return result, nil
}

// Purge forgets versions strictly below retainVersion and reports whether any
// partition changed. Boundary nodes are always retained, including partitions
// whose version drops to zero: a surviving boundary may be needed by a later
// fine-grained write, and deleting it during expiration could merge two cells
// that must later diverge.
func (h *IntervalHistory) Purge(retainVersion uint64) (changed bool) {
	if h.root == nil {
		return false
	}
	var walk func(*historyNode)
	walk = func(n *historyNode) {
		if n == nil {
			return
		}
		walk(n.left)
		if n.value < retainVersion {
			if n.value != 0 {
				changed = true
			}
			n.value = 0
		}
		walk(n.right)
		pull(n)
	}
	walk(h.root)
	return changed
}

// snapshotEntry is one materialized partition of an IntervalHistory.
type snapshotEntry struct {
	begin []byte
	value uint64
}

// entries materializes partitions in key order. It is primarily intended for
// tests and diagnostics.
func (h *IntervalHistory) entries() []snapshotEntry {
	out := make([]snapshotEntry, 0, h.size)
	var walk func(*historyNode)
	walk = func(n *historyNode) {
		if n == nil {
			return
		}
		walk(n.left)
		out = append(out, snapshotEntry{begin: append([]byte(nil), n.key...), value: n.value})
		walk(n.right)
	}
	walk(h.root)
	return out
}
