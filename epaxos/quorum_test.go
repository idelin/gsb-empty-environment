package epaxos_test

import (
	"testing"

	epaxos "prescreen.local/ps-df01babca9/epaxos"
)

func TestFastQuorumFormulaN3AndN5(t *testing.T) {
	tests := []struct {
		n            int
		fastExpected int
		slowExpected int
	}{
		{n: 3, fastExpected: 2, slowExpected: 2},
		{n: 5, fastExpected: 3, slowExpected: 3},
		{n: 4, fastExpected: 3, slowExpected: 3},
		{n: 6, fastExpected: 5, slowExpected: 4},
		{n: 7, fastExpected: 5, slowExpected: 4},
	}

	for _, tc := range tests {
		t.Run("N="+string(rune('0'+tc.n)), func(t *testing.T) {
			fast, err := epaxos.FastQuorumSize(tc.n)
			if err != nil {
				t.Fatalf("FastQuorumSize(%d) error: %v", tc.n, err)
			}
			if fast != tc.fastExpected {
				t.Fatalf("FastQuorumSize(%d) = %d, want %d", tc.n, fast, tc.fastExpected)
			}
			if literal := epaxos.FastQuorum(tc.n / 2); literal != tc.fastExpected {
				t.Fatalf("FastQuorum(F=%d) = %d, want %d", tc.n/2, literal, tc.fastExpected)
			}
			if slow := epaxos.SlowQuorumSize(tc.n); slow != tc.slowExpected {
				t.Fatalf("SlowQuorumSize(%d) = %d, want %d", tc.n, slow, tc.slowExpected)
			}
			policy, err := epaxos.NewQuorumPolicy(tc.n)
			if err != nil {
				t.Fatalf("NewQuorumPolicy(%d) error: %v", tc.n, err)
			}
			if !policy.FastHasQuorum(tc.fastExpected) || policy.FastHasQuorum(tc.fastExpected-1) {
				t.Fatalf("fast quorum boundary wrong for policy %+v", policy)
			}
			if !policy.SlowHasQuorum(tc.slowExpected) || policy.SlowHasQuorum(tc.slowExpected-1) {
				t.Fatalf("slow quorum boundary wrong for policy %+v", policy)
			}
		})
	}
}

func TestFastQuorumLiteralFormula(t *testing.T) {
	cases := map[int]int{
		0: 0,
		1: 2,
		2: 3,
		3: 5,
		4: 6,
		5: 8,
	}
	for f, want := range cases {
		if got := epaxos.FastQuorum(f); got != want {
			t.Errorf("FastQuorum(%d) = %d, want %d", f, got, want)
		}
	}
}

func TestFastQuorumSetContainsLeaderAndIsDeterministic(t *testing.T) {
	nodes := []epaxos.NodeID{"dc-e", "dc-d", "dc-c", "dc-b", "dc-a"}
	for _, leader := range nodes {
		first, err := epaxos.FastQuorumSet(nodes, leader)
		if err != nil {
			t.Fatalf("FastQuorumSet leader=%s: %v", leader, err)
		}
		second, _ := epaxos.FastQuorumSet(nodes, leader)
		if len(first) != 3 {
			t.Fatalf("quorum set size = %d, want 3: %v", len(first), first)
		}
		if first[0] != leader {
			t.Fatalf("quorum set must start with leader, got %v", first)
		}
		if !containsNode(first, leader) {
			t.Fatalf("leader %s missing from %v", leader, first)
		}
		if !nodeSlicesEqual(first, second) {
			t.Fatalf("quorum sets are not deterministic: %v vs %v", first, second)
		}
	}

	if _, err := epaxos.FastQuorumSet(nodes, "missing"); err == nil {
		t.Fatal("expected error for unknown leader")
	}
}

func containsNode(nodes []epaxos.NodeID, wanted epaxos.NodeID) bool {
	for _, node := range nodes {
		if node == wanted {
			return true
		}
	}
	return false
}

func nodeSlicesEqual(a, b []epaxos.NodeID) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
