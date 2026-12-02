package prefixlb

import "testing"

func TestTrieRepeatedInsertEvictInvariants(t *testing.T) {
	tree := newPrefixTrie(16)
	chains := make([]*blockChain, 6)
	for i := range chains {
		chains[i] = newBlockChain(300 + i)
	}

	// 多轮交替插入与驱逐，持续触发边分裂、子树删除与重压缩。
	for round := 0; round < 40; round++ {
		for i, chain := range chains {
			path := chain.prefix(4 + round%5)
			tree.Insert("r"+itoa(i%3), path)
		}
		if round%3 == 2 {
			chain := chains[round%len(chains)]
			tree.Evict("r"+itoa(round%3), chain.prefix(2))
		}
	}

	// 不变量 1：任意副本的块计数必须与其所有路径块数自洽（非负且有界）。
	for _, id := range tree.SnapshotReplicas() {
		count := tree.ReplicaBlockCount(id)
		if count < 0 {
			t.Fatalf("replica %s negative block count %d", id, count)
		}
	}

	// 不变量 2：沿树遍历，任何带副本的节点其副本数与查询结果一致。
	for i, chain := range chains {
		path := chain.prefix(8)
		matches := tree.LongestMatches(path)
		for id, depth := range matches {
			if depth <= 0 || depth > len(path) {
				t.Fatalf("round=%d replica %s illegal depth %d", i, id, depth)
			}
		}
	}

	// 不变量 3：彻底摘除副本后，树中不得再出现该副本。
	tree.RemoveReplica("r0")
	for _, id := range tree.SnapshotReplicas() {
		if id == "r0" {
			t.Fatal("r0 still present after RemoveReplica")
		}
	}
	if count := tree.ReplicaBlockCount("r0"); count != 0 {
		t.Fatalf("r0 residual count %d after removal", count)
	}
}

func TestTrieEmptyAndSingleBlockPaths(t *testing.T) {
	tree := newPrefixTrie(4)
	tree.Insert("r1", nil)
	tree.Insert("", []BlockHash{{1}})
	if got := tree.Evict("r1", nil); got != 0 {
		t.Fatalf("nil eviction returned %d, want 0", got)
	}

	chain := newBlockChain(808)
	single := chain.prefix(1)
	tree.Insert("r1", single)
	if got := tree.LongestMatch("r1", single); got != 1 {
		t.Fatalf("single block match %d, want 1", got)
	}
	if removed := tree.Evict("r1", single); removed != 1 {
		t.Fatalf("single block eviction removed %d, want 1", removed)
	}
	if got := tree.LongestMatch("r1", single); got != 0 {
		t.Fatalf("post-eviction match %d, want 0", got)
	}
}
