package rendezvous

import (
	"errors"
	"fmt"
	"sort"
	"time"
)

// Clock is the time source used by the coordinator. The default SystemClock
// wraps time.Now; tests may substitute a custom clock if needed.
type Clock interface {
	Now() time.Time
}

// SystemClock uses the wall clock.
type SystemClock struct{}

// Now returns the current wall-clock time.
func (SystemClock) Now() time.Time { return time.Now() }

// RankAssigner maps the members of a closing round to dense rank-ordered
// NodeInfo values. The returned slice must contain exactly one entry per
// member with ranks forming the contiguous set [0, len-1].
type RankAssigner func(members map[string]*NodeInfo) []NodeInfo

// SortedNodeRankAssigner is the default deterministic policy: ranks are
// assigned in lexicographic NodeID order. Stable node IDs therefore yield
// stable rank mappings across rounds and restarts.
func SortedNodeRankAssigner(members map[string]*NodeInfo) []NodeInfo {
	ids := make([]string, 0, len(members))
	for id := range members {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	nodes := make([]NodeInfo, 0, len(ids))
	for rank, id := range ids {
		member := members[id]
		member.Rank = rank
		nodes = append(nodes, *member)
	}
	return nodes
}

// Config tunes rendezvous timing and optional wiring.
type Config struct {
	// MinNodes is the lower bound of the elastic membership range. A round
	// cannot close on timeout unless at least MinNodes members have joined.
	MinNodes int

	// MaxNodes is the upper bound. As soon as a round reaches MaxNodes it
	// closes atomically and immediately.
	MaxNodes int

	// JoinTimeout is the window during which late joiners are accepted after
	// the round first reaches MinNodes. The round closes when the window
	// elapses (provided MinNodes is still satisfied).
	JoinTimeout time.Duration

	// HeartbeatTimeout is the liveness deadline for members of the governing
	// view. A member whose LastSeen age exceeds it is treated as failed and
	// triggers a new rendezvous epoch.
	HeartbeatTimeout time.Duration

	// SweepInterval is how often the background reconciler checks round
	// closure deadlines and heartbeat liveness.
	SweepInterval time.Duration

	// Clock overrides the time source. Nil uses SystemClock.
	Clock Clock

	// EventHandler receives lifecycle events after the coordinator lock is
	// released. It must not call back into the coordinator synchronously in a
	// way that depends on lock ordering; the default is no handler.
	EventHandler func(Event)

	// AssignRanks overrides rank assignment. Nil uses SortedNodeRankAssigner.
	AssignRanks RankAssigner

	// ShardStore backs the default CheckpointManager created by
	// NewCoordinator. Nil uses an in-memory store.
	ShardStore ShardStore

	// Checkpoints injects an existing CheckpointManager. When nil the
	// coordinator creates one backed by ShardStore (or a memory store).
	Checkpoints *CheckpointManager
}

func (c Config) withDefaults() Config {
	if c.MinNodes == 0 {
		c.MinNodes = 1
	}
	if c.MaxNodes == 0 {
		c.MaxNodes = 64
	}
	if c.JoinTimeout == 0 {
		c.JoinTimeout = 10 * time.Second
	}
	if c.HeartbeatTimeout == 0 {
		c.HeartbeatTimeout = 30 * time.Second
	}
	if c.SweepInterval == 0 {
		c.SweepInterval = 100 * time.Millisecond
	}
	if c.Clock == nil {
		c.Clock = SystemClock{}
	}
	if c.AssignRanks == nil {
		c.AssignRanks = SortedNodeRankAssigner
	}
	return c
}

func (c Config) validate() error {
	var problems []error
	if c.MinNodes < 1 {
		problems = append(problems, fmt.Errorf("%w: MinNodes must be >= 1, got %d", ErrInvalidConfig, c.MinNodes))
	}
	if c.MaxNodes < c.MinNodes {
		problems = append(problems, fmt.Errorf("%w: MaxNodes(%d) must be >= MinNodes(%d)", ErrInvalidConfig, c.MaxNodes, c.MinNodes))
	}
	if c.JoinTimeout <= 0 {
		problems = append(problems, fmt.Errorf("%w: JoinTimeout must be > 0", ErrInvalidConfig))
	}
	if c.HeartbeatTimeout <= 0 {
		problems = append(problems, fmt.Errorf("%w: HeartbeatTimeout must be > 0", ErrInvalidConfig))
	}
	if c.SweepInterval <= 0 {
		problems = append(problems, fmt.Errorf("%w: SweepInterval must be > 0", ErrInvalidConfig))
	}
	return errors.Join(problems...)
}
