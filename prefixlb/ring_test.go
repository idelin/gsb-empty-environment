package prefixlb

import "testing"

func TestHashRingStableAndBalanced(t *testing.T) {
	ring := newHashRing(64)
	ids := []string{"r0", "r1", "r2", "r3"}
	ring.rebuild(ids)

	// 相同 key 稳定命中。
	first := ring.Get("conv-42")
	for i := 0; i < 10; i++ {
		if got := ring.Get("conv-42"); got != first {
			t.Fatalf("ring lookup unstable: %s vs %s", got, first)
		}
	}

	// 大量 key 下每个副本都应分到流量。
	hits := map[string]int{}
	for i := 0; i < 400; i++ {
		hits[ring.Get("key-"+itoa(i))]++
	}
	for _, id := range ids {
		if hits[id] == 0 {
			t.Fatalf("replica %s received no traffic: %v", id, hits)
		}
	}
}

func TestRemapRatioOnScaleOut(t *testing.T) {
	oldIDs := []string{"r0", "r1", "r2", "r3"}
	newIDs := []string{"r0", "r1", "r2", "r3", "r4"}

	keys := make([]string, 2000)
	for i := range keys {
		keys[i] = "session-" + itoa(i)
	}

	ratio := remapRatio(oldIDs, newIDs, 64, keys)
	// 一致性哈希扩 1 个副本，理想重映射比例约 1/(N+1)=20%，留出统计波动区间。
	if ratio < 0.1 || ratio > 0.3 {
		t.Fatalf("scale-out remap ratio %.3f outside [0.1, 0.3]", ratio)
	}

	// 相同拓扑重映射必须为 0。
	if ratio := remapRatio(oldIDs, oldIDs, 64, keys); ratio != 0 {
		t.Fatalf("identical topology remap ratio %.3f, want 0", ratio)
	}
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	neg := i < 0
	if neg {
		i = -i
	}
	var buf [20]byte
	pos := len(buf)
	for i > 0 {
		pos--
		buf[pos] = byte('0' + i%10)
		i /= 10
	}
	if neg {
		pos--
		buf[pos] = '-'
	}
	return string(buf[pos:])
}
