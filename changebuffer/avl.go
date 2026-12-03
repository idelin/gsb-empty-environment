package changebuffer

import "math"

// avlNode is one node of the ordered Change Buffer tree. The node key is the
// full OpKey tuple; the payload is the increment itself.
type avlNode struct {
	op     *Op
	left   *avlNode
	right  *avlNode
	height int
}

func avlHeight(n *avlNode) int {
	if n == nil {
		return 0
	}
	return n.height
}

func (n *avlNode) updateHeight() {
	n.height = 1 + maxInt(avlHeight(n.left), avlHeight(n.right))
}

func avlRotateRight(y *avlNode) *avlNode {
	x := y.left
	y.left = x.right
	x.right = y
	y.updateHeight()
	x.updateHeight()
	return x
}

func avlRotateLeft(x *avlNode) *avlNode {
	y := x.right
	x.right = y.left
	y.left = x
	x.updateHeight()
	y.updateHeight()
	return y
}

func avlBalance(n *avlNode) *avlNode {
	n.updateHeight()
	balance := avlHeight(n.left) - avlHeight(n.right)
	if balance > 1 {
		if avlHeight(n.left.left) < avlHeight(n.left.right) {
			n.left = avlRotateLeft(n.left)
		}
		return avlRotateRight(n)
	}
	if balance < -1 {
		if avlHeight(n.right.right) < avlHeight(n.right.left) {
			n.right = avlRotateRight(n.right)
		}
		return avlRotateLeft(n)
	}
	return n
}

// opTree is an AVL balanced ordered tree of *Op keyed by OpKey.
type opTree struct {
	root *avlNode
	size int
}

func newOpTree() *opTree { return &opTree{} }

// insert adds op. Keys are expected unique (the engine assigns a unique SeqNo);
// a duplicate key replaces the stored operation.
func (t *opTree) insert(op *Op) {
	var added bool
	t.root, added = t.insertNode(t.root, op)
	if added {
		t.size++
	}
}

func (t *opTree) insertNode(n *avlNode, op *Op) (*avlNode, bool) {
	if n == nil {
		return &avlNode{op: op, height: 1}, true
	}
	switch op.Key.Compare(n.op.Key) {
	case -1:
		var added bool
		n.left, added = t.insertNode(n.left, op)
		return avlBalance(n), added
	case 1:
		var added bool
		n.right, added = t.insertNode(n.right, op)
		return avlBalance(n), added
	default:
		n.op = op
		return n, false
	}
}

// delete removes key. It reports whether a node was removed.
func (t *opTree) delete(key OpKey) bool {
	removed := false
	t.root = t.deleteNode(t.root, key, &removed)
	if removed {
		t.size--
	}
	return removed
}

func (t *opTree) deleteNode(n *avlNode, key OpKey, removed *bool) *avlNode {
	if n == nil {
		return nil
	}
	switch key.Compare(n.op.Key) {
	case -1:
		n.left = t.deleteNode(n.left, key, removed)
	case 1:
		n.right = t.deleteNode(n.right, key, removed)
	default:
		*removed = true
		if n.left == nil {
			return n.right
		}
		if n.right == nil {
			return n.left
		}
		successor := avlMinNode(n.right)
		n.op = successor.op
		n.right = t.deleteNode(n.right, successor.op.Key, removed)
	}
	return avlBalance(n)
}

func avlMinNode(n *avlNode) *avlNode {
	for n.left != nil {
		n = n.left
	}
	return n
}

// collectRange appends every op whose key is in [lo, hi] in ascending key
// order (in-order traversal with subtree pruning).
func (t *opTree) collectRange(lo, hi OpKey, out *[]*Op) {
	t.collectRangeNode(t.root, lo, hi, out)
}

func (t *opTree) collectRangeNode(n *avlNode, lo, hi OpKey, out *[]*Op) {
	if n == nil {
		return
	}
	if n.op.Key.Compare(lo) > 0 {
		t.collectRangeNode(n.left, lo, hi, out)
	}
	if n.op.Key.Compare(lo) >= 0 && n.op.Key.Compare(hi) <= 0 {
		*out = append(*out, n.op)
	}
	if n.op.Key.Compare(hi) < 0 {
		t.collectRangeNode(n.right, lo, hi, out)
	}
}

// all returns every stored op in ascending OpKey order.
func (t *opTree) all() []*Op {
	var out []*Op
	lo := OpKey{Space: 0, Page: 0, Seq: 0}
	hi := OpKey{Space: math.MaxUint32, Page: math.MaxUint32, Seq: math.MaxUint64}
	t.collectRange(lo, hi, &out)
	return out
}

// height returns the tree height (0 for empty). Used by tests/invariants.
func (t *opTree) height() int { return avlHeight(t.root) }
