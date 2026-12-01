package gcra

import (
	"context"
	"errors"
	"fmt"
	"time"
)

// FetchLease implements LeaseFetcher. It atomically settles a replacement
// lease, reserves the requested batch through GCRA, and records the lease.
func (c *Coordinator) FetchLease(ctx context.Context, request FetchRequest) (Lease, error) {
	if err := ctx.Err(); err != nil {
		return Lease{}, err
	}
	if request.NodeID == "" {
		return Lease{}, invalidLeaseRequest("node id is empty")
	}
	if request.Key == "" {
		return Lease{}, invalidLeaseRequest("key is empty")
	}
	if request.Wanted <= 0 {
		return Lease{}, invalidLeaseRequest("wanted tokens must be positive")
	}
	if request.Wanted > c.cfg.MaxBatchTokens {
		return Lease{}, invalidLeaseRequest("wanted %d exceeds max batch %d", request.Wanted, c.cfg.MaxBatchTokens)
	}

	now := request.Now
	if now.IsZero() {
		now = time.Now()
	}
	ttl := request.TTL
	if ttl <= 0 {
		ttl = c.cfg.DefaultLeaseTTL
	}
	if ttl > c.cfg.MaxLeaseTTL {
		ttl = c.cfg.MaxLeaseTTL
	}

	shard := c.shardForKey(request.Key)
	shard.mu.Lock()
	defer shard.mu.Unlock()

	if request.ReplaceLeaseID != "" {
		_, err := settleLeaseLocked(shard, request.ReplaceLeaseID, request.ReplaceConsumed, now)
		if err != nil && !errors.Is(err, ErrLeaseNotActive) && !errors.Is(err, ErrLeaseNotFound) {
			return Lease{}, err
		}
	}

	limiter := shard.limiterForKeyLocked(request.Key, c.cfg.DefaultConfig)
	decision, err := limiter.Consume(request.Wanted, now)
	if err != nil {
		return Lease{}, err
	}
	if !decision.Allowed {
		return Lease{}, &RateLimitError{Key: request.Key, Decision: decision}
	}

	shard.nextLease++
	currentConfig := limiter.Config()
	lease := &Lease{
		ID:                      LeaseID(fmt.Sprintf("shard-%d-lease-%d", shard.index, shard.nextLease)),
		NodeID:                  request.NodeID,
		Key:                     request.Key,
		Shard:                   shard.index,
		Granted:                 request.Wanted,
		IssuedAt:                now,
		ExpiresAt:               now.Add(ttl),
		ConfigVersion:           decision.ConfigVersion,
		EmissionInterval:        currentConfig.EmissionInterval,
		DelayVariationTolerance: currentConfig.DelayVariationTolerance,
		State:                   LeaseActive,
	}
	shard.leases[lease.ID] = lease
	return *lease, nil
}

// ReturnLease implements LeaseFetcher. It validates cumulative consumption
// and refunds every unused granted token to GCRA.
func (c *Coordinator) ReturnLease(ctx context.Context, request ReturnRequest) (ReturnReceipt, error) {
	if err := ctx.Err(); err != nil {
		return ReturnReceipt{}, err
	}
	if request.LeaseID == "" {
		return ReturnReceipt{}, invalidLeaseRequest("lease id is empty")
	}
	if request.Consumed < 0 {
		return ReturnReceipt{}, fmt.Errorf("%w: consumed cannot be negative", ErrInvalidLeaseConsumption)
	}
	now := request.Now
	if now.IsZero() {
		now = time.Now()
	}

	shard := c.shardForKey(request.Key)
	shard.mu.Lock()
	defer shard.mu.Unlock()
	return settleLeaseLocked(shard, request.LeaseID, request.Consumed, now)
}

// ExpireDue automatically closes active leases whose expiry is at or before
// now and returns their coordinator-known unused amount. Normal edge nodes
// settle actual consumption first via ReturnLease; this handles orphaned
// leases from crashed nodes.
func (c *Coordinator) ExpireDue(now time.Time) []Lease {
	if now.IsZero() {
		now = time.Now()
	}
	expired := make([]Lease, 0)
	for _, shard := range c.shards {
		shard.mu.Lock()
		for _, lease := range shard.leases {
			if lease.State != LeaseActive || lease.ExpiresAt.After(now) {
				continue
			}
			released := lease.Granted - lease.Consumed
			if released > 0 {
				if limiter := shard.limiters[lease.Key]; limiter != nil {
					_ = limiter.Rollback(released, now)
				}
			}
			lease.State = LeaseExpired
			lease.ReturnedAt = now
			expired = append(expired, *lease)
		}
		shard.mu.Unlock()
	}
	return expired
}

// KeySnapshot returns ledger and GCRA state for one key.
func (c *Coordinator) KeySnapshot(key string) KeySnapshot {
	shard := c.shardForKey(key)
	shard.mu.Lock()
	defer shard.mu.Unlock()

	snapshot := KeySnapshot{Key: key}
	if limiter := shard.limiters[key]; limiter != nil {
		state := limiter.Snapshot()
		snapshot.Config = state.Config
		snapshot.ConfigVersion = state.ConfigVersion
		snapshot.TAT = state.TAT
		snapshot.TATNanos = state.TATNanos
		snapshot.Initialized = state.Initialized
	}
	for _, lease := range shard.leases {
		if lease.Key != key {
			continue
		}
		switch lease.State {
		case LeaseActive:
			snapshot.ActiveLeases++
			snapshot.ActiveGranted += lease.Granted
			snapshot.ActiveReportedUsed += lease.Consumed
		case LeaseReturned:
			snapshot.ReturnedLeases++
		case LeaseExpired:
			snapshot.ExpiredLeases++
		}
	}
	return snapshot
}

// Stats returns aggregate coordinator counters.
func (c *Coordinator) Stats() CoordinatorStats {
	stats := CoordinatorStats{Shards: len(c.shards)}
	for _, shard := range c.shards {
		shard.mu.Lock()
		stats.Keys += len(shard.limiters)
		for _, lease := range shard.leases {
			switch lease.State {
			case LeaseActive:
				stats.ActiveLeases++
				stats.ActiveGranted += lease.Granted
			case LeaseReturned:
				stats.ReturnedLeases++
			case LeaseExpired:
				stats.ExpiredLeases++
			}
		}
		shard.mu.Unlock()
	}
	return stats
}

func settleLeaseLocked(shard *coordinatorShard, id LeaseID, consumed int64, now time.Time) (ReturnReceipt, error) {
	lease, ok := shard.leases[id]
	if !ok {
		return ReturnReceipt{}, fmt.Errorf("%w: %s", ErrLeaseNotFound, id)
	}
	if lease.State != LeaseActive {
		return ReturnReceipt{}, fmt.Errorf("%w: %s state=%s", ErrLeaseNotActive, id, lease.State)
	}
	if consumed < 0 || consumed > lease.Granted {
		return ReturnReceipt{}, fmt.Errorf("%w: id=%s consumed=%d granted=%d", ErrInvalidLeaseConsumption, id, consumed, lease.Granted)
	}

	released := lease.Granted - consumed
	if released > 0 {
		if limiter := shard.limiters[lease.Key]; limiter != nil {
			if err := limiter.Rollback(released, now); err != nil {
				return ReturnReceipt{}, err
			}
		}
	}

	lease.Consumed = consumed
	lease.State = LeaseReturned
	lease.ReturnedAt = now
	return ReturnReceipt{
		LeaseID:        lease.ID,
		Consumed:       consumed,
		ReleasedTokens: released,
		State:          lease.State,
	}, nil
}
