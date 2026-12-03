package apf

import (
	"fmt"
)

// ShardSelector implements shuffle sharding for one PriorityLevel queue set:
// a FlowDistinguisher deterministically selects a random-looking hand of
// HandSize shard indices out of Queues, and the caller picks the lightest
// shard among that hand. Mapping is a pure function of (seed, distinguisher)
// and is stable across runs and architectures.
type ShardSelector struct {
	queues   int
	handSize int
	seed     uint64
}

// NewShardSelector validates and constructs a selector. A non-positive
// handSize defaults to min(9, queues); handSize larger than queues is clamped.
// A zero seed uses a fixed process-wide constant.
func NewShardSelector(queues, handSize int, seed uint64) (*ShardSelector, error) {
	if queues <= 0 {
		return nil, fmt.Errorf("%w: queues must be positive, got %d", ErrInvalidConfig, queues)
	}
	if handSize <= 0 {
		handSize = min(9, queues)
	}
	if handSize > queues {
		handSize = queues
	}
	if seed == 0 {
		seed = 0x5EED_4A7E_5EED_0001
	}
	return &ShardSelector{queues: queues, handSize: handSize, seed: seed}, nil
}

// Queues returns the total shard count.
func (s *ShardSelector) Queues() int { return s.queues }

// HandSize returns the hand size.
func (s *ShardSelector) HandSize() int { return s.handSize }

// Seed returns the shuffle seed.
func (s *ShardSelector) Seed() uint64 { return s.seed }

// HandFor returns a fresh slice of handSize distinct queue indices for the
// given flow distinguisher. The order is the deterministic shuffle order and
// the returned set (not necessarily the order) is what matters.
func (s *ShardSelector) HandFor(distinguisher string) []int {
	seed := fnv1a64WithSeed(distinguisher, s.seed)
	rng := newSplitMix64(seed)
	perm := make([]int, s.queues)
	for i := range perm {
		perm[i] = i
	}
	// Fisher-Yates driven by the seeded PRNG.
	for i := s.queues - 1; i > 0; i-- {
		j := int(rng.next() % uint64(i+1))
		perm[i], perm[j] = perm[j], perm[i]
	}
	hand := make([]int, s.handSize)
	copy(hand, perm[:s.handSize])
	return hand
}

// SelectLightest returns the hand candidate with the smallest backlog
// (waiting request count). Ties resolve to the smallest queue index so the
// choice is fully deterministic.
func SelectLightest(hand []int, backlog []int) int {
	best := hand[0]
	bestBacklog := backlog[best]
	for _, q := range hand[1:] {
		if b := backlog[q]; b < bestBacklog || (b == bestBacklog && q < best) {
			best = q
			bestBacklog = b
		}
	}
	return best
}

// fnv1a64WithSeed computes FNV-1a 64 over s after mixing in a seed, so two
// queue sets with different seeds never correlate their hands.
func fnv1a64WithSeed(s string, seed uint64) uint64 {
	h := uint64(1469598103934665603) ^ seed
	for i := 0; i < len(s); i++ {
		h ^= uint64(s[i])
		h *= 1099511628211
	}
	return h
}

// splitMix64 is a small deterministic pseudo-random generator (stdlib only).
type splitMix64 struct {
	state uint64
}

func newSplitMix64(seed uint64) *splitMix64 {
	return &splitMix64{state: seed}
}

func (r *splitMix64) next() uint64 {
	r.state += 0x9E3779B97F4A7C15
	z := r.state
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9
	z = (z ^ (z >> 27)) * 0x94D049BB133111EB
	return z ^ (z >> 31)
}
