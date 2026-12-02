package prefixlb

import "testing"

// blockChain 为单个测试构造一条独立的链式块哈希序列：
// chain.prefix(n) 与 chain.prefix(m)（n<m）严格满足前缀关系。
type blockChain struct {
	hashes []BlockHash
}

func newBlockChain(salt int) *blockChain {
	return &blockChain{hashes: []BlockHash{HashBlock(BlockHash{}, salt)}}
}

// prefix 返回该链上前 n 个块（n>=1）。
func (c *blockChain) prefix(n int) []BlockHash {
	for len(c.hashes) < n {
		prev := c.hashes[len(c.hashes)-1]
		c.hashes = append(c.hashes, HashBlock(prev, len(c.hashes)+1))
	}
	out := make([]BlockHash, n)
	copy(out, c.hashes[:n])
	return out
}

// cold 返回与任何链都不共享前缀的独立路径。
func coldBlocks(salt, n int) []BlockHash {
	out := make([]BlockHash, n)
	prev := HashBlock(BlockHash{}, salt)
	for i := range out {
		out[i] = prev
		prev = HashBlock(prev, 10_000+i)
	}
	return out
}

func TestTrieInsertAndLongestMatch(t *testing.T) {
	tree := newPrefixTrie(8)
	chain := newBlockChain(1)

	r1Path := chain.prefix(4)
	r2Path := chain.prefix(6)
	r3Path := chain.prefix(2)

	tree.Insert("r1", r1Path)
	tree.Insert("r2", r2Path)
	tree.Insert("r3", r3Path)

	// 查询完整 r1 路径。
	matches := tree.LongestMatches(r1Path)
	if matches["r1"] != 4 {
		t.Fatalf("r1 matched %d, want 4", matches["r1"])
	}
	if matches["r2"] != 4 {
		t.Fatalf("r2 matched %d, want 4 (r2 cached a longer prefix)", matches["r2"])
	}
	if matches["r3"] != 2 {
		t.Fatalf("r3 matched %d, want 2", matches["r3"])
	}

	// 查询更长路径（树中只缓存到前 4 块）。
	longer := chain.prefix(6)
	matches = tree.LongestMatches(longer)
	if matches["r1"] != 4 || matches["r2"] != 6 || matches["r3"] != 2 {
		t.Fatalf("unexpected longer matches: %v", matches)
	}

	// 查询完全陌生的路径。
	cold := coldBlocks(999, 3)
	if got := tree.LongestMatches(cold); len(got) != 0 {
		t.Fatalf("cold query should have no match, got %v", got)
	}
}

func TestTrieEdgeSplitReplicatesReplicaSet(t *testing.T) {
	tree := newPrefixTrie(8)
	chain := newBlockChain(2)

	full := chain.prefix(5)
	tree.Insert("r1", full)

	// 在压缩边内部插入一个更短的共享前缀，触发分裂。
	short := chain.prefix(3)
	tree.Insert("r2", short)

	matches := tree.LongestMatches(full)
	if matches["r1"] != 5 {
		t.Fatalf("r1 want full 5, got %d", matches["r1"])
	}
	// r2 只缓存前 3 块，不应出现在更深节点。
	if matches["r2"] != 3 {
		t.Fatalf("r2 want 3, got %d", matches["r2"])
	}

	// r1 必然也缓存前 3 块（中段节点继承副本集合）。
	matchesShort := tree.LongestMatches(short)
	if matchesShort["r1"] != 3 || matchesShort["r2"] != 3 {
		t.Fatalf("split prefix matches wrong: %v", matchesShort)
	}
}

func TestTrieEvictSubtreeAndRecompress(t *testing.T) {
	tree := newPrefixTrie(8)
	chain := newBlockChain(3)

	path1 := chain.prefix(4)
	path2 := chain.prefix(7)
	tree.Insert("r1", path1)
	tree.Insert("r2", path2)

	// r1 驱逐前 2 块对应的前缀，r1 的整棵子树（4 个块）都应失效。
	evictPath := chain.prefix(2)
	removed := tree.Evict("r1", evictPath)
	if removed != 4 {
		t.Fatalf("r1 eviction removed %d blocks, want 4", removed)
	}

	matches := tree.LongestMatches(path1)
	if _, ok := matches["r1"]; ok {
		t.Fatalf("r1 should have no match after eviction, got %v", matches)
	}
	// r2 不受影响。
	if matches["r2"] != 4 {
		t.Fatalf("r2 should still match 4 blocks of path1, got %d", matches["r2"])
	}

	// r1 块条目计数归零；r2 仍为 4。
	if count := tree.ReplicaBlockCount("r1"); count != 0 {
		t.Fatalf("r1 block count %d, want 0", count)
	}
	if count := tree.ReplicaBlockCount("r2"); count != 7 {
		t.Fatalf("r2 block count %d, want 7", count)
	}
}

func TestTrieEvictInsideCompressedEdge(t *testing.T) {
	tree := newPrefixTrie(8)
	chain := newBlockChain(4)
	full := chain.prefix(4)
	tree.Insert("r1", full)

	// 驱逐点落在单条压缩边内部（第 3 块处）。
	inside := chain.prefix(3)
	removed := tree.Evict("r1", inside)
	if removed != 4 {
		t.Fatalf("inside-edge eviction removed %d, want 4", removed)
	}
	if count := tree.ReplicaBlockCount("r1"); count != 0 {
		t.Fatalf("r1 residual blocks %d, want 0", count)
	}
	if got := tree.LongestMatch("r1", full); got != 0 {
		t.Fatalf("r1 residual match %d, want 0", got)
	}
}

func TestTrieRemoveReplicaAndEvictionRing(t *testing.T) {
	tree := newPrefixTrie(2)
	chain := newBlockChain(5)

	tree.Insert("r1", chain.prefix(3))
	tree.Insert("r2", chain.prefix(4))

	if removed := tree.RemoveReplica("r1"); removed != 3 {
		t.Fatalf("RemoveReplica removed %d, want 3", removed)
	}
	replicas := tree.SnapshotReplicas()
	if len(replicas) != 1 || replicas[0] != "r2" {
		t.Fatalf("remaining replicas = %v, want [r2]", replicas)
	}

	// 驱逐事件环容量为 2，写入 3 条后只保留最新 2 条且顺序正确。
	for i := 0; i < 3; i++ {
		tree.recordEvent(EvictionEvent{ReplicaID: "r2", PathLen: i + 1})
	}
	events := tree.EvictionEvents()
	if len(events) != 2 {
		t.Fatalf("ring size %d, want 2", len(events))
	}
	if events[0].PathLen != 2 || events[1].PathLen != 3 {
		t.Fatalf("ring ordering wrong: %+v", events)
	}
	if count := tree.EvictionCount(); count != 3 {
		t.Fatalf("eviction count %d, want 3", count)
	}
}

func TestTrieNestedPrefixesStayIndependent(t *testing.T) {
	tree := newPrefixTrie(8)
	chain := newBlockChain(6)
	short := chain.prefix(3)
	long := chain.prefix(5)
	tree.Insert("r1", short)
	tree.Insert("r2", long)

	if got := tree.LongestMatch("r1", short); got != 3 {
		t.Fatalf("r1 short match %d, want 3", got)
	}
	if got := tree.LongestMatch("r2", long); got != 5 {
		t.Fatalf("r2 long match %d, want 5", got)
	}
	if got := tree.LongestMatch("r1", long); got != 3 {
		t.Fatalf("r1 nested match %d, want 3", got)
	}
	if got := tree.LongestMatch("r2", short); got != 3 {
		t.Fatalf("r2 on shorter query %d, want 3", got)
	}
}
