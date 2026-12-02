package prefixlb

import (
	"crypto/sha256"
	"encoding/binary"
	"sort"
	"sync"
	"time"
)

// BlockHash 是一个 Token 块（block/chunk）的内容寻址哈希。
// 同一会话中块哈希按顺序拼接即构成 KV 缓存的前缀路径。
type BlockHash [32]byte

// HashBlock 返回（前缀哈希、块内 Token 数）对应的确定性块哈希。
// 调用方可以把上一块的 BlockHash 作为 prefixHash 传入，形成链式块序列；
// 也可以直接对原始块字节做 sha256 后转换为 BlockHash。
func HashBlock(prefixHash BlockHash, tokens int) BlockHash {
	h := sha256.New()
	h.Write(prefixHash[:])
	var buf [8]byte
	binary.LittleEndian.PutUint64(buf[:], uint64(tokens))
	h.Write(buf[:])
	var out BlockHash
	copy(out[:], h.Sum(nil))
	return out
}

// trieNode 是压缩前缀树节点。edge 是父节点到本节点的压缩边（一段连续块哈希）。
type trieNode struct {
	edge     []BlockHash
	children []*trieNode
	// replicas 记录已缓存「根 -> 本节点」完整路径的副本集合。
	replicas map[string]struct{}
}

func newNode(edge []BlockHash) *trieNode {
	return &trieNode{
		edge:     append([]BlockHash(nil), edge...),
		replicas: make(map[string]struct{}),
	}
}

func (n *trieNode) findChild(first BlockHash) *trieNode {
	// 副本扇出通常很小，线性扫描即可，避免额外 map 的维护成本。
	for _, child := range n.children {
		if len(child.edge) > 0 && child.edge[0] == first {
			return child
		}
	}
	return nil
}

// commonPrefix 返回两个块序列的公共前缀长度。
func commonPrefix(a, b []BlockHash) int {
	limit := len(a)
	if len(b) < limit {
		limit = len(b)
	}
	for i := 0; i < limit; i++ {
		if a[i] != b[i] {
			return i
		}
	}
	return limit
}

// EvictionEvent 记录一次副本主动上报的 LRU 块驱逐，用于运维观测与同步审计。
type EvictionEvent struct {
	ReplicaID    string
	PathLen      int
	RemovedCount int
	At           time.Time
}

// prefixTrie 是线程安全的压缩前缀树，维护各副本已缓存块序列并保留驱逐事件环。
type prefixTrie struct {
	mu sync.RWMutex

	root *trieNode

	evictionMu    sync.Mutex
	evictionRing  []EvictionEvent
	evictionHead  int
	evictionCount int64
	insertCount   int64
}

func newPrefixTrie(eventRingSize int) *prefixTrie {
	if eventRingSize <= 0 {
		eventRingSize = 256
	}
	return &prefixTrie{
		root:         &trieNode{replicas: make(map[string]struct{})},
		evictionRing: make([]EvictionEvent, 0, eventRingSize),
	}
}

// Insert 标记副本 replicaID 已缓存完整路径 blocks（同时隐含缓存其全部前缀）。
func (t *prefixTrie) Insert(replicaID string, blocks []BlockHash) {
	if replicaID == "" || len(blocks) == 0 {
		return
	}
	t.mu.Lock()
	defer t.mu.Unlock()

	node := t.root
	remaining := blocks
	for len(remaining) > 0 {
		child := node.findChild(remaining[0])
		if child == nil {
			leaf := newNode(remaining)
			leaf.replicas[replicaID] = struct{}{}
			node.children = append(node.children, leaf)
			t.insertCount++
			return
		}

		cp := commonPrefix(remaining, child.edge)
		if cp == len(child.edge) {
			// 整条压缩边命中：副本缓存了该边代表的每一个块。
			child.replicas[replicaID] = struct{}{}
			node = child
			remaining = remaining[cp:]
			continue
		}

		// 部分命中：在 cp 处分裂，中段节点继承原子节点的副本集合，
		// 因为这些副本都缓存过完整旧边，必然也缓存分裂点处的前缀。
		mid := newNode(child.edge[:cp])
		mid.replicas[replicaID] = struct{}{}
		for id := range child.replicas {
			mid.replicas[id] = struct{}{}
		}
		child.edge = child.edge[cp:]
		mid.children = []*trieNode{child}

		// 用新的中段节点替换父节点中的旧子节点。
		replacing := false
		for i, candidate := range node.children {
			if candidate == child {
				node.children[i] = mid
				replacing = true
				break
			}
		}
		if !replacing {
			node.children = append(node.children, mid)
		}

		rest := remaining[cp:]
		if len(rest) == 0 {
			// 新路径在分裂点结束：中段节点已登记该副本，直接完成。
			t.insertCount++
			return
		}
		leaf := newNode(rest)
		leaf.replicas[replicaID] = struct{}{}
		mid.children = append(mid.children, leaf)
		t.insertCount++
		return
	}

	// 所有块都被现有压缩边完整消费：在路径末端节点登记副本。
	node.replicas[replicaID] = struct{}{}
	t.insertCount++
}

// LongestMatches 返回每个已在树中登记的副本对 blocks 的最长匹配前缀块数。
func (t *prefixTrie) LongestMatches(blocks []BlockHash) map[string]int {
	result := make(map[string]int)
	if len(blocks) == 0 {
		return result
	}
	t.mu.RLock()
	defer t.mu.RUnlock()

	node := t.root
	matched := 0
	remaining := blocks

	// 根节点不承载副本（空路径没有可复用块）。
	for len(remaining) > 0 {
		child := node.findChild(remaining[0])
		if child == nil {
			return result
		}
		cp := commonPrefix(remaining, child.edge)
		if cp == 0 {
			return result
		}
		if cp < len(child.edge) {
			// 压缩边部分命中：子节点代表的前缀比公共部分更长，
			// 子节点上的副本只能复用 matched + cp 个块。
			for id := range child.replicas {
				// 祖先节点可能已写入更短匹配，这里用更深的匹配覆盖。
				result[id] = matched + cp
			}
			return result
		}
		matched += cp
		for id := range child.replicas {
			// 深度递增，直接覆盖为当前（更长的）匹配块数。
			result[id] = matched
		}
		node = child
		remaining = remaining[cp:]
	}
	return result
}

// LongestMatch 返回单个副本的最长匹配前缀块数（未登记返回 0）。
func (t *prefixTrie) LongestMatch(replicaID string, blocks []BlockHash) int {
	if replicaID == "" {
		return 0
	}
	return t.LongestMatches(blocks)[replicaID]
}

// Evict 移除副本在 path 及其所有后代路径上的缓存登记，并压缩清理空分支。
// 返回该副本被移除的块条目数量。
func (t *prefixTrie) Evict(replicaID string, path []BlockHash) int {
	if replicaID == "" || len(path) == 0 {
		return 0
	}
	t.mu.Lock()
	defer t.mu.Unlock()

	node := t.root
	remaining := path
	for len(remaining) > 0 {
		child := node.findChild(remaining[0])
		if child == nil {
			return 0
		}
		cp := commonPrefix(remaining, child.edge)
		if cp == 0 {
			return 0
		}
		if cp < len(child.edge) {
			// 驱逐点落在压缩边内部：先分裂出与 path 对齐的中段节点。
			mid := newNode(child.edge[:cp])
			for id := range child.replicas {
				mid.replicas[id] = struct{}{}
			}
			child.edge = child.edge[cp:]
			mid.children = []*trieNode{child}
			for i, candidate := range node.children {
				if candidate == child {
					node.children[i] = mid
					break
				}
			}
			node = mid
			remaining = remaining[cp:]
			if len(remaining) > 0 {
				return 0
			}
			break
		}
		node = child
		remaining = remaining[cp:]
	}

	removed := t.evictReplica(node, replicaID)
	t.cleanup(node)
	return removed
}

// evictReplica 递归地从 node 及其后代删除副本，按节点压缩边长度累计移除块数。
func (t *prefixTrie) evictReplica(node *trieNode, replicaID string) int {
	removed := 0
	if _, ok := node.replicas[replicaID]; ok {
		delete(node.replicas, replicaID)
		removed += len(node.edge)
	}
	for _, child := range node.children {
		removed += t.evictReplica(child, replicaID)
	}
	return removed
}

// cleanup 自底向上删除空节点并重新压缩单链。
func (t *prefixTrie) cleanup(start *trieNode) {
	var walk func(parent, node *trieNode)
	walk = func(parent, node *trieNode) {
		for i := 0; i < len(node.children); i++ {
			walk(node, node.children[i])
		}
		if node == t.root {
			return
		}
		if len(node.replicas) == 0 && len(node.children) == 0 {
			parent.removeChild(node)
			return
		}
		if len(node.replicas) == 0 && len(node.children) == 1 {
			only := node.children[0]
			merged := append(append([]BlockHash(nil), node.edge...), only.edge...)
			node.edge = merged
			node.replicas = only.replicas
			node.children = only.children
		}
	}
	walk(t.root, start)
}

func (n *trieNode) removeChild(target *trieNode) {
	for i, child := range n.children {
		if child == target {
			n.children = append(n.children[:i], n.children[i+1:]...)
			return
		}
	}
}

// RemoveReplica 摘除副本在整棵树中的全部缓存登记。
func (t *prefixTrie) RemoveReplica(replicaID string) int {
	t.mu.Lock()
	defer t.mu.Unlock()
	removed := t.evictReplica(t.root, replicaID)
	delete(t.root.replicas, replicaID)
	t.cleanup(t.root)
	return removed
}

// ReplicaBlockCount 返回副本当前登记的块条目总数。
func (t *prefixTrie) ReplicaBlockCount(replicaID string) int {
	t.mu.RLock()
	defer t.mu.RUnlock()
	total := 0
	var walk func(node *trieNode)
	walk = func(node *trieNode) {
		if _, ok := node.replicas[replicaID]; ok {
			total += len(node.edge)
		}
		for _, child := range node.children {
			walk(child)
		}
	}
	walk(t.root)
	return total
}

// SnapshotReplicas 返回当前树中至少有一条缓存路径的副本 ID 有序列表。
func (t *prefixTrie) SnapshotReplicas() []string {
	t.mu.RLock()
	defer t.mu.RUnlock()
	seen := make(map[string]struct{})
	var walk func(node *trieNode)
	walk = func(node *trieNode) {
		for id := range node.replicas {
			seen[id] = struct{}{}
		}
		for _, child := range node.children {
			walk(child)
		}
	}
	walk(t.root)
	out := make([]string, 0, len(seen))
	for id := range seen {
		out = append(out, id)
	}
	sort.Strings(out)
	return out
}

// recordEvent 在环形缓冲中追加一条驱逐事件。
func (t *prefixTrie) recordEvent(ev EvictionEvent) {
	capacity := cap(t.evictionRing)
	t.evictionMu.Lock()
	defer t.evictionMu.Unlock()
	if len(t.evictionRing) < capacity {
		t.evictionRing = append(t.evictionRing, ev)
	} else {
		t.evictionRing[t.evictionHead] = ev
	}
	t.evictionHead = (t.evictionHead + 1) % capacity
	t.evictionCount++
}

// EvictionEvents 按时间先后返回事件环中的驱逐事件副本。
func (t *prefixTrie) EvictionEvents() []EvictionEvent {
	t.evictionMu.Lock()
	defer t.evictionMu.Unlock()
	n := len(t.evictionRing)
	out := make([]EvictionEvent, 0, n)
	if n < cap(t.evictionRing) {
		out = append(out, t.evictionRing...)
		return out
	}
	for i := 0; i < n; i++ {
		out = append(out, t.evictionRing[(t.evictionHead+i)%n])
	}
	return out
}

// EvictionCount 返回累计驱逐上报次数（含已被环覆盖的事件）。
func (t *prefixTrie) EvictionCount() int64 {
	t.evictionMu.Lock()
	defer t.evictionMu.Unlock()
	return t.evictionCount
}

// InsertCount 返回累计插入次数。
func (t *prefixTrie) InsertCount() int64 {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return t.insertCount
}
