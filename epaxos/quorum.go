package epaxos

import (
	"fmt"
	"sort"
)

// FastQuorum implements the task's asymmetric EPaxos formula:
//
//	F + floor((F+1)/2)
//
// where integer division performs the floor. In the cluster-size helper F is
// floor(N/2), matching the N=3 -> 2 and N=5 -> 3 cases.
func FastQuorum(F int) int {
	if F < 0 {
		return 0
	}
	return F + (F+1)/2
}

// FastQuorumSize returns the Fast-Path quorum for N replicas using
// F = floor(N/2).
func FastQuorumSize(n int) (int, error) {
	if n < 3 {
		return 0, fmt.Errorf("epaxos: EPaxos cluster requires at least 3 replicas, got %d", n)
	}
	return FastQuorum(n / 2), nil
}

// MustFastQuorumSize panics if n is invalid. It is intended for tests and
// static cluster configuration.
func MustFastQuorumSize(n int) int {
	quorum, err := FastQuorumSize(n)
	if err != nil {
		panic(err)
	}
	return quorum
}

// SlowQuorumSize returns the standard majority quorum floor(N/2)+1 used by
// Accept and Explicit Prepare.
func SlowQuorumSize(n int) int {
	if n <= 0 {
		return 0
	}
	return n/2 + 1
}

// QuorumPolicy captures the two quorum sizes for one immutable cluster.
type QuorumPolicy struct {
	N    int
	Fast int
	Slow int
}

// NewQuorumPolicy builds and validates a policy.
func NewQuorumPolicy(n int) (QuorumPolicy, error) {
	fast, err := FastQuorumSize(n)
	if err != nil {
		return QuorumPolicy{}, err
	}
	return QuorumPolicy{N: n, Fast: fast, Slow: SlowQuorumSize(n)}, nil
}

// FastHasQuorum reports whether count satisfies the Fast-Path size.
func (q QuorumPolicy) FastHasQuorum(count int) bool {
	return count >= q.Fast
}

// SlowHasQuorum reports whether count satisfies the majority size.
func (q QuorumPolicy) SlowHasQuorum(count int) bool {
	return count >= q.Slow
}

// FastQuorumSet returns a deterministic Fast-Path participant set containing
// leader. The remaining members are selected in sorted NodeID order.
func FastQuorumSet(nodes []NodeID, leader NodeID) ([]NodeID, error) {
	policy, err := NewQuorumPolicy(len(nodes))
	if err != nil {
		return nil, err
	}
	exists := false
	for _, node := range nodes {
		if node == leader {
			exists = true
			break
		}
	}
	if !exists {
		return nil, fmt.Errorf("epaxos: leader %q is not in cluster", leader)
	}

	sortedNodes := append([]NodeID(nil), nodes...)
	sort.Slice(sortedNodes, func(i, j int) bool { return sortedNodes[i] < sortedNodes[j] })
	set := []NodeID{leader}
	for _, node := range sortedNodes {
		if len(set) >= policy.Fast {
			break
		}
		if node == leader {
			continue
		}
		set = append(set, node)
	}
	if len(set) != policy.Fast {
		return nil, fmt.Errorf("epaxos: cannot build fast quorum of %d from %d nodes", policy.Fast, len(nodes))
	}
	return set, nil
}
