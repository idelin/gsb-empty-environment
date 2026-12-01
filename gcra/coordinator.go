package gcra

import (
	"context"
	"fmt"
	"hash/fnv"
	"sync"
	"time"
)

// CoordinatorConfig configures the central sharded quota coordinator.
type CoordinatorConfig struct {
	ShardCount      int
	DefaultConfig   Config
	DefaultLeaseTTL time.Duration
	MaxLeaseTTL     time.Duration
	MaxBatchTokens  int64
}

// DefaultCoordinatorConfig returns a conservative 100 tokens/s, burst 10
// coordinator with 16 shards and five-second leases.
func DefaultCoordinatorConfig() CoordinatorConfig {
	cfg, err := ConfigFromRate(100, 10)
	if err != nil {
		panic(err)
	}
	return CoordinatorConfig{
		ShardCount:      16,
		DefaultConfig:   cfg,
		DefaultLeaseTTL: 5 * time.Second,
		MaxLeaseTTL:     30 * time.Second,
		MaxBatchTokens:  1 << 20,
	}
}

// KeySnapshot is the coordinator-visible state for one quota key.
type KeySnapshot struct {
	Key                string
	Config             Config
	ConfigVersion      uint64
	TAT                time.Time
	TATNanos           int64
	Initialized        bool
	ActiveLeases       int
	ActiveGranted      int64
	ActiveReportedUsed int64
	ReturnedLeases     int
	ExpiredLeases      int
}

// CoordinatorStats contains aggregate ledger counters.
type CoordinatorStats struct {
	Shards         int
	Keys           int
	ActiveLeases   int
	ActiveGranted  int64
	ReturnedLeases int
	ExpiredLeases  int
}

type coordinatorShard struct {
	index     int
	mu        sync.Mutex
	limiters  map[string]*GCRA
	leases    map[LeaseID]*Lease
	nextLease uint64
}

// Coordinator is the central GCRA and batch-lease authority. Each key is
// consistently routed to one shard, and all ledger transitions for that key
// are serialized by its shard lock.
type Coordinator struct {
	cfg    CoordinatorConfig
	shards []*coordinatorShard
}

// NewCoordinator creates a coordinator and applies defaults to zero fields.
func NewCoordinator(cfg CoordinatorConfig) *Coordinator {
	if cfg.ShardCount <= 0 {
		cfg.ShardCount = 16
	}
	if cfg.DefaultConfig.Validate() != nil {
		cfg.DefaultConfig = MustConfigFromBurstTokens(10*time.Millisecond, 10)
	}
	if cfg.DefaultLeaseTTL <= 0 {
		cfg.DefaultLeaseTTL = 5 * time.Second
	}
	if cfg.MaxLeaseTTL <= 0 {
		cfg.MaxLeaseTTL = 30 * time.Second
	}
	if cfg.MaxBatchTokens <= 0 {
		cfg.MaxBatchTokens = 1 << 20
	}

	shards := make([]*coordinatorShard, cfg.ShardCount)
	for i := range shards {
		shards[i] = &coordinatorShard{
			index:    i,
			limiters: make(map[string]*GCRA),
			leases:   make(map[LeaseID]*Lease),
		}
	}
	return &Coordinator{cfg: cfg, shards: shards}
}

// ShardCount returns the number of coordinator shards.
func (c *Coordinator) ShardCount() int { return len(c.shards) }

// UpdateConfig hot-updates the GCRA configuration for key. The TAT is
// smoothly rescaled inside GCRA.UpdateConfig.
func (c *Coordinator) UpdateConfig(key string, cfg Config, now time.Time) error {
	shard := c.shardForKey(key)
	shard.mu.Lock()
	defer shard.mu.Unlock()
	limiter := shard.limiterForKeyLocked(key, c.cfg.DefaultConfig)
	return limiter.UpdateConfig(cfg, now)
}

// Config returns the current configuration for key, creating the default
// limiter state if necessary.
func (c *Coordinator) Config(key string) Config {
	shard := c.shardForKey(key)
	shard.mu.Lock()
	defer shard.mu.Unlock()
	return shard.limiterForKeyLocked(key, c.cfg.DefaultConfig).Config()
}

// Consume directly applies a GCRA consumption to a key without a lease.
func (c *Coordinator) Consume(ctx context.Context, key string, tokens int64, now time.Time) (Decision, error) {
	if err := ctx.Err(); err != nil {
		return Decision{}, err
	}
	shard := c.shardForKey(key)
	shard.mu.Lock()
	limiter := shard.limiterForKeyLocked(key, c.cfg.DefaultConfig)
	shard.mu.Unlock()
	return limiter.Consume(tokens, now)
}

// Rollback directly refunds GCRA units for a key.
func (c *Coordinator) Rollback(ctx context.Context, key string, tokens int64, now time.Time) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	shard := c.shardForKey(key)
	shard.mu.Lock()
	limiter := shard.limiterForKeyLocked(key, c.cfg.DefaultConfig)
	shard.mu.Unlock()
	return limiter.Rollback(tokens, now)
}

func (c *Coordinator) shardForKey(key string) *coordinatorShard {
	hash := fnv.New32a()
	_, _ = hash.Write([]byte(key))
	return c.shards[int(hash.Sum32())%len(c.shards)]
}

func (s *coordinatorShard) limiterForKeyLocked(key string, defaultConfig Config) *GCRA {
	limiter, ok := s.limiters[key]
	if !ok {
		limiter = MustNewGCRA(defaultConfig)
		s.limiters[key] = limiter
	}
	return limiter
}

func invalidLeaseRequest(format string, args ...any) error {
	return fmt.Errorf("%w: %s", ErrInvalidRequest, fmt.Sprintf(format, args...))
}
