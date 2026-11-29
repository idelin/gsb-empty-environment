package fdbresolver

import "bytes"

// ShardRouter statically maps a key range to one shard index. An
// implementation maps a range to the shard owning its inclusive begin key.
// A range spanning a shard split must be cut at the split by the caller
// before resolution, so that every submitted range is local to one shard.
type ShardRouter interface {
	ShardFor(key []byte) int
	NumShards() int
}

// PrefixRouter partitions the ordered byte key space using strictly
// increasing upper bounds. Boundaries[i] is the first key not owned by
// shard i. Keys at or beyond the final boundary belong to the last shard.
type PrefixRouter struct {
	boundaries [][]byte
}

// NewPrefixRouter copies and validates strictly increasing shard boundaries.
// With n boundaries there are n+1 shards.
func NewPrefixRouter(boundaries [][]byte) (*PrefixRouter, error) {
	if len(boundaries) == 0 {
		return nil, ErrInvalidRange
	}
	copied := make([][]byte, len(boundaries))
	for i, boundary := range boundaries {
		if len(boundary) == 0 {
			return nil, ErrEmptyKey
		}
		if i > 0 && bytes.Compare(boundaries[i-1], boundary) >= 0 {
			return nil, ErrInvalidRange
		}
		copied[i] = append([]byte(nil), boundary...)
	}
	return &PrefixRouter{boundaries: copied}, nil
}

// NumShards returns the number of key-space shards.
func (p *PrefixRouter) NumShards() int { return len(p.boundaries) + 1 }

// ShardFor maps a key to its static shard.
func (p *PrefixRouter) ShardFor(key []byte) int {
	for i, boundary := range p.boundaries {
		if bytes.Compare(key, boundary) < 0 {
			return i
		}
	}
	return len(p.boundaries)
}

// IsLocal reports whether the half-open range [begin, end) is fully contained
// in one shard. A range that ends exactly on a boundary stays local because
// its end is exclusive.
func (p *PrefixRouter) IsLocal(begin, end []byte) bool {
	beginShard := p.ShardFor(begin)
	endShard := p.ShardFor(end)
	if endShard == beginShard {
		return true
	}
	// end is exclusive: ending exactly on beginShard's upper boundary keeps
	// every real key of the range inside beginShard.
	return endShard == beginShard+1 &&
		beginShard < len(p.boundaries) &&
		bytes.Equal(end, p.boundaries[beginShard])
}

// shardVerdict holds the phase-one result for one shard.
type shardVerdict struct {
	shard    int
	indexes  []int
	scratch  *IntervalHistory
	outcomes []Outcome
}

// localRangeChecker is implemented by routers that can tell whether a range
// stays inside one shard. PrefixRouter satisfies it.
type localRangeChecker interface {
	IsLocal(begin, end []byte) bool
}

// Coordinator fans a batch out to statically sharded Resolvers and merges
// their verdicts with a two-phase protocol.
type Coordinator struct {
	router      ShardRouter
	resolvers   []*Resolver
	window      uint64
	nextVersion uint64
}

// NewCoordinator builds one Resolver per router shard. A zero window selects
// DefaultWindow.
func NewCoordinator(router ShardRouter, window uint64) (*Coordinator, error) {
	if router == nil || router.NumShards() <= 0 {
		return nil, ErrInvalidRange
	}
	if window == 0 {
		window = DefaultWindow
	}
	count := router.NumShards()
	resolvers := make([]*Resolver, count)
	for i := range resolvers {
		resolvers[i] = NewResolver(window)
	}
	return &Coordinator{
		router:      router,
		resolvers:   resolvers,
		window:      window,
		nextVersion: 1,
	}, nil
}

// NumShards returns the number of coordinated shards.
func (c *Coordinator) NumShards() int { return len(c.resolvers) }

// Window returns the configured retained version window.
func (c *Coordinator) Window() uint64 { return c.window }

// Shard returns the resolver for shard index i.
func (c *Coordinator) Shard(i int) *Resolver { return c.resolvers[i] }

// MinReadableVersion returns the global oldest readable version. Every shard
// advances in lockstep, so all shards currently expose the same value.
func (c *Coordinator) MinReadableVersion() uint64 {
	return c.resolvers[0].MinReadableVersion()
}

// NextVersion returns the commit version that the next batch will use.
func (c *Coordinator) NextVersion() uint64 { return c.nextVersion }

// Purge explicitly expires all shard histories.
func (c *Coordinator) Purge() bool {
	changed := false
	for _, resolver := range c.resolvers {
		if resolver.Purge() {
			changed = true
		}
	}
	return changed
}

// buildShardPlan groups transaction indexes per shard while preserving batch
// order within each shard.
func (c *Coordinator) buildShardPlan(batch []Transaction) ([][]int, error) {
	plans := make([][]int, len(c.resolvers))
	for i := range batch {
		touched := map[int]struct{}{}
		add := func(ranges []Range) error {
			for _, rng := range ranges {
				if checker, ok := c.router.(localRangeChecker); ok &&
					!checker.IsLocal(rng.Begin, rng.End) {
					return ErrInvalidRange
				}
				// Ranges are sharded by their inclusive begin key. Callers
				// must split any range that crosses a static shard boundary
				// before submitting it.
				beginShard := c.router.ShardFor(rng.Begin)
				touched[beginShard] = struct{}{}
			}
			return nil
		}
		if err := add(batch[i].ReadConflictRanges); err != nil {
			return nil, err
		}
		if err := add(batch[i].WriteConflictRanges); err != nil {
			return nil, err
		}
		for shard := range touched {
			plans[shard] = append(plans[shard], i)
		}
	}
	return plans, nil
}

// ResolveBatch performs two-phase coordinated resolution and allocates one
// fresh commit version per batch.
func (c *Coordinator) ResolveBatch(batch []Transaction) ([]Outcome, error) {
	if len(batch) == 0 {
		return []Outcome{}, nil
	}
	return c.resolveAt(batch, c.nextVersion)
}

// ResolveBatchAt resolves a batch at an explicitly supplied commit version,
// supporting shared or adjacent versions across batches.
func (c *Coordinator) ResolveBatchAt(batch []Transaction, commitVersion uint64) ([]Outcome, error) {
	if commitVersion == 0 {
		return nil, ErrInvalidVersion
	}
	if len(batch) == 0 {
		return []Outcome{}, nil
	}
	return c.resolveAt(batch, commitVersion)
}

func (c *Coordinator) resolveAt(batch []Transaction, commitVersion uint64) ([]Outcome, error) {
	if err := validateTransactions(batch); err != nil {
		return nil, err
	}
	plans, err := c.buildShardPlan(batch)
	if err != nil {
		return nil, err
	}

	outcomes := make([]Outcome, len(batch))
	for i := range outcomes {
		outcomes[i].Decision = Commit
	}

	// Phase one: probe every involved shard against global history plus a
	// per-shard scratch map. Global histories are not modified here, so a
	// later rejection leaves no partial commit behind.
	verdicts := make([]shardVerdict, 0, len(c.resolvers))
	for shard, indexes := range plans {
		if len(indexes) == 0 {
			continue
		}
		resolver := c.resolvers[shard]
		scratch := NewIntervalHistory()
		shardOutcomes := probeShard(
			resolver.history,
			scratch,
			batch,
			indexes,
			resolver.minReadable,
			commitVersion,
		)
		verdicts = append(verdicts, shardVerdict{
			shard:    shard,
			indexes:  indexes,
			scratch:  scratch,
			outcomes: shardOutcomes,
		})
		for _, idx := range indexes {
			if shardOutcomes[idx].Decision != Commit {
				outcomes[idx] = shardOutcomes[idx]
			}
		}
	}

	// Merge requires every involved shard to accept every involved
	// transaction. Any rejection aborts the whole transaction everywhere.
	accepted := make([]bool, len(batch))
	for i := range batch {
		accepted[i] = outcomes[i].Decision == Commit
	}

	// Phase two: atomically install reserved writes only for globally
	// accepted transactions, then advance all shards in lockstep.
	for _, verdict := range verdicts {
		resolver := c.resolvers[verdict.shard]
		for _, idx := range verdict.indexes {
			if !accepted[idx] {
				continue
			}
			for _, rng := range batch[idx].WriteConflictRanges {
				if err := resolver.history.AddRange(rng.Begin, rng.End, commitVersion); err != nil {
					return nil, err
				}
			}
		}
	}

	for _, resolver := range c.resolvers {
		if err := resolver.Advance(commitVersion); err != nil {
			return nil, err
		}
	}
	if commitVersion >= c.nextVersion {
		c.nextVersion = commitVersion + 1
	}

	for i := range outcomes {
		if accepted[i] {
			outcomes[i] = Outcome{Decision: Commit, CommitVersion: commitVersion}
		}
	}
	return outcomes, nil
}
