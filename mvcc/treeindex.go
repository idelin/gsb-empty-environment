package mvcc

import (
	"bytes"
	"sort"
	"sync"
)

// bTreeMaxKeys 是 B 树节点允许的最大键数量。
const bTreeMaxKeys = 32

// bTreeNode 是 B 树节点。叶子节点使用 vals，内部节点使用 children，
// 内部节点的 vals 元素保持为 nil 以便与 keys 下标对齐。
type bTreeNode struct {
	keys     [][]byte
	vals     []*keyIndex
	children []*bTreeNode
}

func (n *bTreeNode) leaf() bool { return len(n.children) == 0 }

// bTree 是零依赖的内存 B 树，按键的字典序存储 keyIndex。
// 键只会插入不会做结构性删除：压缩后清空的 keyIndex 以空节点形式保留，
// 遍历时跳过；键重新 Put 时复用该 keyIndex 开启新一代。
type bTree struct {
	root  *bTreeNode
	count int
}

func (t *bTree) get(k []byte) (*keyIndex, bool) {
	if t.root == nil {
		return nil, false
	}
	return t.root.get(k)
}

func (n *bTreeNode) get(k []byte) (*keyIndex, bool) {
	i := sort.Search(len(n.keys), func(i int) bool {
		return bytes.Compare(n.keys[i], k) >= 0
	})
	if n.leaf() {
		if i < len(n.keys) && bytes.Equal(n.keys[i], k) {
			return n.vals[i], true
		}
		return nil, false
	}
	if i < len(n.keys) && bytes.Equal(n.keys[i], k) {
		i++
	}
	return n.children[i].get(k)
}

func (t *bTree) insert(k []byte, v *keyIndex) {
	if t.root == nil {
		t.root = &bTreeNode{
			keys: [][]byte{append([]byte(nil), k...)},
			vals: []*keyIndex{v},
		}
		t.count++
		return
	}
	if len(t.root.keys) == bTreeMaxKeys {
		newRoot := &bTreeNode{children: []*bTreeNode{t.root}}
		t.splitChild(newRoot, 0)
		t.root = newRoot
	}
	t.insertNonFull(t.root, k, v)
	t.count++
}

func (t *bTree) splitChild(parent *bTreeNode, i int) {
	child := parent.children[i]
	mid := len(child.keys) / 2
	midKey := append([]byte(nil), child.keys[mid]...)
	right := &bTreeNode{}
	var midVal *keyIndex
	if child.leaf() {
		midVal = child.vals[mid]
		right.keys = append(right.keys, child.keys[mid+1:]...)
		right.vals = append(right.vals, child.vals[mid+1:]...)
		child.keys = child.keys[:mid]
		child.vals = child.vals[:mid]
	} else {
		right.keys = append(right.keys, child.keys[mid+1:]...)
		right.children = append(right.children, child.children[mid+1:]...)
		child.keys = child.keys[:mid]
		child.children = child.children[:mid+1]
	}
	parent.keys = append(parent.keys, nil)
	copy(parent.keys[i+1:], parent.keys[i:])
	parent.keys[i] = midKey
	parent.vals = append(parent.vals, nil)
	copy(parent.vals[i+1:], parent.vals[i:])
	parent.vals[i] = midVal
	parent.children = append(parent.children, nil)
	copy(parent.children[i+2:], parent.children[i+1:])
	parent.children[i+1] = right
}

func (t *bTree) insertNonFull(n *bTreeNode, k []byte, v *keyIndex) {
	i := sort.Search(len(n.keys), func(i int) bool {
		return bytes.Compare(n.keys[i], k) >= 0
	})
	if n.leaf() {
		n.keys = append(n.keys, nil)
		copy(n.keys[i+1:], n.keys[i:])
		n.keys[i] = append([]byte(nil), k...)
		n.vals = append(n.vals, nil)
		copy(n.vals[i+1:], n.vals[i:])
		n.vals[i] = v
		return
	}
	if i < len(n.keys) && bytes.Equal(n.keys[i], k) {
		i++
	}
	if len(n.children[i].keys) == bTreeMaxKeys {
		t.splitChild(n, i)
		if bytes.Compare(k, n.keys[i]) > 0 {
			i++
		}
	}
	t.insertNonFull(n.children[i], k, v)
}

// inorder 按键升序遍历全部 keyIndex，回调返回 false 时终止。
func (t *bTree) inorder(f func(*keyIndex) bool) {
	if t.root == nil {
		return
	}
	t.root.inorder(f)
}

func (n *bTreeNode) inorder(f func(*keyIndex) bool) bool {
	for i := 0; i < len(n.keys); i++ {
		if !n.leaf() {
			if !n.children[i].inorder(f) {
				return false
			}
		}
		if n.vals[i] != nil && !f(n.vals[i]) {
			return false
		}
	}
	if !n.leaf() {
		return n.children[len(n.keys)].inorder(f)
	}
	return true
}

// sinceEntry 是 treeIndex.RangeSince 的单键结果。
type sinceEntry struct {
	key  []byte
	revs []Revision
}

// treeIndex 是并发安全的多版本键索引，等价于 etcd 的 treeIndex。
type treeIndex struct {
	mu   sync.RWMutex
	tree *bTree
}

func newTreeIndex() *treeIndex {
	return &treeIndex{tree: &bTree{}}
}

// Put 为键追加一个修改版本，键首次出现或上一代已终结时自动创建 keyIndex/新一代。
func (ti *treeIndex) Put(key []byte, rev Revision) {
	ti.mu.Lock()
	defer ti.mu.Unlock()
	ki, ok := ti.tree.get(key)
	if !ok {
		ki = newKeyIndex(key)
		ti.tree.insert(key, ki)
	}
	ki.put(rev)
}

// Tombstone 为键追加墓碑版本；键不存在时返回 ErrRevisionNotFound。
func (ti *treeIndex) Tombstone(key []byte, rev Revision) error {
	ti.mu.Lock()
	defer ti.mu.Unlock()
	ki, ok := ti.tree.get(key)
	if !ok || ki.isEmpty() {
		return ErrRevisionNotFound
	}
	return ki.tombstone(rev)
}

// Get 查询 atRev 时刻键的索引状态。
func (ti *treeIndex) Get(key []byte, atRev Revision) (mod, created Revision, version int64, err error) {
	ti.mu.RLock()
	defer ti.mu.RUnlock()
	ki, ok := ti.tree.get(key)
	if !ok || ki.isEmpty() {
		return Revision{}, Revision{}, 0, ErrRevisionNotFound
	}
	return ki.get(atRev)
}

// visit 对区间 [key, rangeEnd) 内的键升序执行回调；rangeEnd 为空表示单键。
func (ti *treeIndex) visit(key, rangeEnd []byte, f func(*keyIndex) bool) {
	ti.mu.RLock()
	defer ti.mu.RUnlock()
	ti.tree.inorder(func(ki *keyIndex) bool {
		if bytes.Compare(ki.key, key) < 0 {
			return true
		}
		if len(rangeEnd) > 0 && bytes.Compare(ki.key, rangeEnd) >= 0 {
			return false
		}
		if len(rangeEnd) == 0 && !bytes.Equal(ki.key, key) {
			return false
		}
		return f(ki)
	})
}

// RangeKeys 收集 atRev 时刻区间内仍然存在（未被删除）的键及其索引状态。
func (ti *treeIndex) RangeKeys(key, rangeEnd []byte, atRev Revision) []struct {
	key     []byte
	mod     Revision
	created Revision
	version int64
} {
	var out []struct {
		key     []byte
		mod     Revision
		created Revision
		version int64
	}
	ti.visit(key, rangeEnd, func(ki *keyIndex) bool {
		mod, created, version, err := ki.get(atRev)
		if err == nil {
			out = append(out, struct {
				key     []byte
				mod     Revision
				created Revision
				version int64
			}{append([]byte(nil), ki.key...), mod, created, version})
		}
		return true
	})
	return out
}

// RangeSince 收集区间内严格晚于 rev 的全部修改版本，结果按 (Main, Sub) 排序，
// 供 Watch 历史回放使用。
func (ti *treeIndex) RangeSince(key, rangeEnd []byte, rev Revision) []sinceEntry {
	var entries []sinceEntry
	ti.visit(key, rangeEnd, func(ki *keyIndex) bool {
		if revs := ki.since(rev); len(revs) > 0 {
			entries = append(entries, sinceEntry{
				key:  append([]byte(nil), ki.key...),
				revs: revs,
			})
		}
		return true
	})
	return entries
}

// Compact 对全部键执行压缩，汇总需要从后端删除的版本与保留版本。
func (ti *treeIndex) Compact(rev Revision) (removed []Revision, keeps []Revision) {
	ti.mu.Lock()
	defer ti.mu.Unlock()
	ti.tree.inorder(func(ki *keyIndex) bool {
		r, keep, found := ki.compact(rev)
		removed = append(removed, r...)
		if found {
			keeps = append(keeps, keep)
		}
		return true
	})
	return removed, keeps
}
