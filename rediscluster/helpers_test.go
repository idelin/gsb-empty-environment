package rediscluster

import (
	"errors"
	"testing"
)

// newTestCluster builds a three-master cluster whose 16384 slots are split
// into three contiguous ranges. The returned owner index for a slot lets
// tests locate the owning node deterministically.
func newTestCluster(t *testing.T) (*Cluster, []*Node) {
	t.Helper()
	cluster := NewCluster()
	nodes := []*Node{
		cluster.AddNode("node-a", "127.0.0.1:7001"),
		cluster.AddNode("node-b", "127.0.0.1:7002"),
		cluster.AddNode("node-c", "127.0.0.1:7003"),
	}
	ranges := [][2]int{
		{0, 5460},
		{5461, 10922},
		{10923, 16383},
	}
	for i, node := range nodes {
		slots := make([]int, 0, ranges[i][1]-ranges[i][0]+1)
		for slot := ranges[i][0]; slot <= ranges[i][1]; slot++ {
			slots = append(slots, slot)
		}
		if _, err := cluster.AssignSlots(node, slots); err != nil {
			t.Fatalf("AssignSlots: %v", err)
		}
	}
	return cluster, nodes
}

// keyForSlot returns a key deterministically hashing to slot.
func keyForSlot(t *testing.T, slot int) string {
	t.Helper()
	for i := 0; ; i++ {
		key := "key" + itoa(i)
		if HashSlot(key) == slot {
			return key
		}
	}
}

// keysForSlot returns n distinct keys hashing to slot.
func keysForSlot(t *testing.T, slot, n int) []string {
	t.Helper()
	out := make([]string, 0, n)
	for i := 0; len(out) < n; i++ {
		key := "mk" + itoa(i)
		if HashSlot(key) == slot {
			out = append(out, key)
		}
	}
	return out
}

// keyNotForSlot returns a key hashing to a different slot.
func keyNotForSlot(t *testing.T, slot int) string {
	t.Helper()
	for i := 0; ; i++ {
		key := "other" + itoa(i)
		if HashSlot(key) != slot {
			return key
		}
	}
}

// absentKeyForSlot returns a distinct key hashing to slot that is guaranteed
// not to collide with keys produced by keyForSlot/keysForSlot prefixes.
func absentKeyForSlot(t *testing.T, slot int) string {
	t.Helper()
	for i := 0; ; i++ {
		key := "absent" + itoa(i)
		if HashSlot(key) == slot {
			return key
		}
	}
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	var buf [20]byte
	pos := len(buf)
	for i > 0 {
		pos--
		buf[pos] = byte('0' + i%10)
		i /= 10
	}
	return string(buf[pos:])
}

func wantRedirect(t *testing.T, err error, kind RedirectKind, slot int, addr string) {
	t.Helper()
	var redirect *RedirectError
	if !errors.As(err, &redirect) {
		t.Fatalf("err = %v, want RedirectError", err)
	}
	if redirect.Kind != kind || redirect.Slot != slot || redirect.Addr != addr {
		t.Fatalf("redirect = %v, want kind=%d slot=%d addr=%s", redirect, kind, slot, addr)
	}
}
