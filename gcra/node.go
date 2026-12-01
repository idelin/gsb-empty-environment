package gcra

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"time"
)

// Source identifies the quota source used by an Acquire decision.
type Source string

const (
	// SourceLease means tokens came from a central batch lease cache.
	SourceLease Source = "lease"
	// SourceFallback means the node used its bounded local fail-safe GCRA.
	SourceFallback Source = "fallback"
)

// NodeOptions configures one edge node's lease cache and adaptive planner.
type NodeOptions struct {
	Clock               Clock
	LeaseTTL            time.Duration
	TargetLeaseDuration time.Duration
	LowWaterLead        time.Duration
	MinBatchTokens      int64
	MaxBatchTokens      int64
	RateWindow          time.Duration
	RateBuckets         int
	FallbackConfig      Config
}

// DefaultNodeOptions returns production-oriented defaults. The default
// fallback is a strict 10 tokens/s local GCRA and must be divided among nodes
// in a cluster deployment so the sum of fallback shares stays bounded.
func DefaultNodeOptions() NodeOptions {
	fallback, err := ConfigFromRate(10, 1)
	if err != nil {
		panic(err)
	}
	return NodeOptions{
		Clock:               SystemClock{},
		LeaseTTL:            5 * time.Second,
		TargetLeaseDuration: 2 * time.Second,
		LowWaterLead:        500 * time.Millisecond,
		MinBatchTokens:      16,
		MaxBatchTokens:      1024,
		RateWindow:          time.Second,
		RateBuckets:         10,
		FallbackConfig:      fallback,
	}
}

func (o NodeOptions) withDefaults() NodeOptions {
	defaults := DefaultNodeOptions()
	if o.Clock == nil {
		o.Clock = defaults.Clock
	}
	if o.LeaseTTL <= 0 {
		o.LeaseTTL = defaults.LeaseTTL
	}
	if o.TargetLeaseDuration <= 0 {
		o.TargetLeaseDuration = defaults.TargetLeaseDuration
	}
	if o.LowWaterLead <= 0 {
		o.LowWaterLead = defaults.LowWaterLead
	}
	if o.MinBatchTokens <= 0 {
		o.MinBatchTokens = defaults.MinBatchTokens
	}
	if o.MaxBatchTokens <= 0 {
		o.MaxBatchTokens = defaults.MaxBatchTokens
	}
	if o.MinBatchTokens > o.MaxBatchTokens {
		o.MinBatchTokens = o.MaxBatchTokens
	}
	if o.RateWindow <= 0 {
		o.RateWindow = defaults.RateWindow
	}
	if o.RateBuckets <= 0 {
		o.RateBuckets = defaults.RateBuckets
	}
	if o.FallbackConfig.Validate() != nil {
		o.FallbackConfig = defaults.FallbackConfig
	}
	return o
}

// AcquireResult describes one edge admission attempt.
type AcquireResult struct {
	Allowed    bool
	Tokens     int64
	Source     Source
	RetryAfter time.Duration
	LeaseID    LeaseID
	Degraded   bool
}

// NodeSnapshot is a point-in-time view of one node/key cache.
type NodeSnapshot struct {
	Key                    string
	LeaseID                LeaseID
	LeaseRemaining         int64
	LeaseConsumed          int64
	LeaseExpiresAt         time.Time
	Degraded               bool
	TotalLeaseAdmitted     int64
	TotalFallbackAdmitted  int64
	TotalRejected          int64
	LastWantedBatch        int64
	EstimatedRatePerSecond int64
	LastError              string
}

// LocalLease is the node-owned cache view of a central lease.
type LocalLease struct {
	Lease
	remaining int64
	consumed  int64
}

type keyState struct {
	mu       sync.Mutex
	fetchMu  sync.Mutex
	tracker  *RateTracker
	fallback *GCRA
	lease    *LocalLease

	totalLeaseAdmitted    int64
	totalFallbackAdmitted int64
	totalRejected         int64
	lastWantedBatch       int64
	lastFetchAt           time.Time
	degraded              bool
	lastErr               error
}

// Node is an edge gateway node with per-key lease caches and a bounded local
// fail-safe GCRA.
type Node struct {
	id       NodeID
	fetcher  LeaseFetcher
	opts     NodeOptions
	statesMu sync.RWMutex
	states   map[string]*keyState
}

// NewNode creates an edge node. fetcher is usually the central Coordinator or
// an RPC client implementing LeaseFetcher.
func NewNode(id NodeID, fetcher LeaseFetcher, options NodeOptions) *Node {
	if fetcher == nil {
		panic("gcra: node requires a non-nil LeaseFetcher")
	}
	options = options.withDefaults()
	return &Node{
		id:      id,
		fetcher: fetcher,
		opts:    options,
		states:  make(map[string]*keyState),
	}
}

// ID returns the node identifier.
func (n *Node) ID() NodeID { return n.id }

// Clock returns the node clock.
func (n *Node) Clock() Clock { return n.opts.Clock }

// Acquire consumes tokens from the local lease when possible. On a cache miss
// it performs one batch fetch; central GCRA rejection is returned as an
// exact Retry-After decision. Transport/coordinator failure switches to the
// bounded local fallback GCRA.
func (n *Node) Acquire(ctx context.Context, key string, tokens int64, now time.Time) (AcquireResult, error) {
	if tokens <= 0 {
		return AcquireResult{Allowed: false, Tokens: tokens}, fmt.Errorf("%w: tokens=%d", ErrInvalidQuantity, tokens)
	}
	if now.IsZero() {
		now = n.opts.Clock.Now()
	}
	state := n.stateForKey(key)

	state.mu.Lock()
	if result, ok := consumeLocalLocked(state, tokens, now); ok {
		state.mu.Unlock()
		return result, nil
	}
	state.mu.Unlock()

	if err := n.fetchLease(ctx, key, now, tokens); err != nil {
		var rateLimit *RateLimitError
		if errors.As(err, &rateLimit) {
			state.mu.Lock()
			state.totalRejected += tokens
			state.mu.Unlock()
			return AcquireResult{
				Allowed:    false,
				Tokens:     tokens,
				RetryAfter: rateLimit.Decision.RetryAfter,
			}, nil
		}
		if !errors.Is(err, ErrCoordinatorUnavailable) {
			return AcquireResult{Allowed: false, Tokens: tokens}, err
		}
		return n.acquireFromFallback(state, tokens, now)
	}

	state.mu.Lock()
	result, ok := consumeLocalLocked(state, tokens, now)
	state.mu.Unlock()
	if ok {
		return result, nil
	}

	state.mu.Lock()
	state.totalRejected += tokens
	state.mu.Unlock()
	return AcquireResult{Allowed: false, Tokens: tokens}, nil
}

// MaybePrefetch fetches a new batch only when no valid lease exists or the
// remaining tokens are at or below the adaptive low watermark.
func (n *Node) MaybePrefetch(ctx context.Context, key string, now time.Time) error {
	if now.IsZero() {
		now = n.opts.Clock.Now()
	}
	state := n.stateForKey(key)
	lowWater := n.lowWatermark(state, now)

	state.mu.Lock()
	lease := state.lease
	needsFetch := lease == nil || !now.Before(lease.ExpiresAt) || lease.remaining <= lowWater
	state.mu.Unlock()

	if !needsFetch {
		return nil
	}
	return n.fetchLease(ctx, key, now, 0)
}

// Prefetch always requests an adaptive batch now.
func (n *Node) Prefetch(ctx context.Context, key string, now time.Time) error {
	if now.IsZero() {
		now = n.opts.Clock.Now()
	}
	return n.fetchLease(ctx, key, now, 0)
}

// ReapKey settles and removes an expired local lease for one key. Network
// failures leave the lease recorded so a later call can retry settlement.
func (n *Node) ReapKey(ctx context.Context, key string, now time.Time) error {
	if now.IsZero() {
		now = n.opts.Clock.Now()
	}
	state := n.stateForKey(key)
	state.fetchMu.Lock()
	defer state.fetchMu.Unlock()

	state.mu.Lock()
	lease := state.lease
	if lease == nil || now.Before(lease.ExpiresAt) {
		state.mu.Unlock()
		return nil
	}
	leaseID := lease.ID
	consumed := lease.consumed
	state.mu.Unlock()

	_, err := n.fetcher.ReturnLease(ctx, ReturnRequest{
		Key:      key,
		LeaseID:  leaseID,
		Consumed: consumed,
		Now:      now,
	})
	if err != nil {
		if errors.Is(err, ErrLeaseNotFound) || errors.Is(err, ErrLeaseNotActive) {
			n.clearLeaseIfMatches(state, leaseID)
			return nil
		}
		state.mu.Lock()
		state.lastErr = err
		state.mu.Unlock()
		return err
	}
	n.clearLeaseIfMatches(state, leaseID)
	return nil
}

// ReapExpired settles all expired leases for all known keys.
func (n *Node) ReapExpired(ctx context.Context, now time.Time) error {
	if now.IsZero() {
		now = n.opts.Clock.Now()
	}
	var firstErr error
	for _, key := range n.Keys() {
		if err := n.ReapKey(ctx, key, now); err != nil && firstErr == nil {
			firstErr = err
		}
	}
	return firstErr
}

// Keys returns all keys with local cache state.
func (n *Node) Keys() []string {
	n.statesMu.RLock()
	defer n.statesMu.RUnlock()
	keys := make([]string, 0, len(n.states))
	for key := range n.states {
		keys = append(keys, key)
	}
	return keys
}

// Snapshot returns a consistent view of one key's node state.
func (n *Node) Snapshot(key string, now time.Time) NodeSnapshot {
	if now.IsZero() {
		now = n.opts.Clock.Now()
	}
	state := n.stateForKey(key)
	rate := state.tracker.TokensPerSecond(now)

	state.mu.Lock()
	defer state.mu.Unlock()
	snapshot := NodeSnapshot{
		Key:                    key,
		LeaseRemaining:         0,
		LeaseConsumed:          0,
		Degraded:               state.degraded,
		TotalLeaseAdmitted:     state.totalLeaseAdmitted,
		TotalFallbackAdmitted:  state.totalFallbackAdmitted,
		TotalRejected:          state.totalRejected,
		LastWantedBatch:        state.lastWantedBatch,
		EstimatedRatePerSecond: rate,
	}
	if state.lastErr != nil {
		snapshot.LastError = state.lastErr.Error()
	}
	if lease := state.lease; lease != nil {
		snapshot.LeaseID = lease.ID
		snapshot.LeaseRemaining = lease.remaining
		snapshot.LeaseConsumed = lease.consumed
		snapshot.LeaseExpiresAt = lease.ExpiresAt
	}
	return snapshot
}

// RunJanitor periodically settles expired leases using the real clock.
func (n *Node) RunJanitor(ctx context.Context, interval time.Duration) {
	if interval <= 0 {
		interval = time.Second
	}
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
			_ = n.ReapExpired(ctx, time.Now())
		}
	}
}

// RunPrefetcher periodically calls MaybePrefetch for keys.
func (n *Node) RunPrefetcher(ctx context.Context, interval time.Duration, keys ...string) {
	if interval <= 0 {
		interval = 100 * time.Millisecond
	}
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
			for _, key := range keys {
				_ = n.MaybePrefetch(ctx, key, time.Now())
			}
		}
	}
}

func (n *Node) stateForKey(key string) *keyState {
	n.statesMu.RLock()
	state := n.states[key]
	n.statesMu.RUnlock()
	if state != nil {
		return state
	}

	n.statesMu.Lock()
	defer n.statesMu.Unlock()
	if state, ok := n.states[key]; ok {
		return state
	}
	state = &keyState{
		tracker:  NewRateTracker(n.opts.RateWindow, n.opts.RateBuckets),
		fallback: MustNewGCRA(n.opts.FallbackConfig),
	}
	n.states[key] = state
	return state
}

func (n *Node) fetchLease(ctx context.Context, key string, now time.Time, hint int64) error {
	state := n.stateForKey(key)
	state.fetchMu.Lock()
	defer state.fetchMu.Unlock()

	state.mu.Lock()
	if localCanConsumeLocked(state, hint, now) {
		state.mu.Unlock()
		return nil
	}
	request := FetchRequest{
		NodeID: n.id,
		Key:    key,
		Wanted: n.planBatch(state, now, hint),
		Now:    now,
		TTL:    n.opts.LeaseTTL,
	}
	if lease := state.lease; lease != nil {
		request.ReplaceLeaseID = lease.ID
		request.ReplaceConsumed = lease.consumed
	}
	state.mu.Unlock()

	lease, err := n.fetcher.FetchLease(ctx, request)
	if err != nil {
		state.mu.Lock()
		state.lastErr = err
		state.degraded = errors.Is(err, ErrCoordinatorUnavailable)
		state.mu.Unlock()
		return err
	}

	state.mu.Lock()
	state.lease = &LocalLease{Lease: lease, remaining: lease.Granted, consumed: 0}
	state.lastWantedBatch = request.Wanted
	state.lastFetchAt = now
	state.lastErr = nil
	state.degraded = false
	state.mu.Unlock()
	return nil
}

func (n *Node) acquireFromFallback(state *keyState, tokens int64, now time.Time) (AcquireResult, error) {
	decision, err := state.fallback.Consume(tokens, now)
	if err != nil {
		return AcquireResult{Allowed: false, Tokens: tokens}, err
	}
	state.tracker.Observe(tokens, now)

	state.mu.Lock()
	defer state.mu.Unlock()
	if decision.Allowed {
		state.totalFallbackAdmitted += tokens
		state.degraded = true
		return AcquireResult{
			Allowed:  true,
			Tokens:   tokens,
			Source:   SourceFallback,
			Degraded: true,
		}, nil
	}
	state.totalRejected += tokens
	return AcquireResult{
		Allowed:    false,
		Tokens:     tokens,
		Source:     SourceFallback,
		RetryAfter: decision.RetryAfter,
		Degraded:   true,
	}, nil
}

func (n *Node) planBatch(state *keyState, now time.Time, hint int64) int64 {
	ratePerSecond := state.tracker.TokensPerSecond(now)
	targetNanos := int64(n.opts.TargetLeaseDuration)
	wanted := ratePerSecond * targetNanos / int64(time.Second)
	if wanted < n.opts.MinBatchTokens {
		wanted = n.opts.MinBatchTokens
	}
	if wanted > n.opts.MaxBatchTokens {
		wanted = n.opts.MaxBatchTokens
	}
	if hint > wanted {
		wanted = hint
	}
	return wanted
}

func (n *Node) lowWatermark(state *keyState, now time.Time) int64 {
	ratePerSecond := state.tracker.TokensPerSecond(now)
	leadNanos := int64(n.opts.LowWaterLead)
	lowWater := ratePerSecond * leadNanos / int64(time.Second)
	minimum := n.opts.MinBatchTokens / 4
	if lowWater < minimum {
		lowWater = minimum
	}
	capacity := n.opts.MaxBatchTokens / 2
	if lowWater > capacity {
		lowWater = capacity
	}
	if lowWater < 1 {
		lowWater = 1
	}
	return lowWater
}

func consumeLocalLocked(state *keyState, tokens int64, now time.Time) (AcquireResult, bool) {
	lease := state.lease
	if !localCanConsumeLocked(state, tokens, now) {
		return AcquireResult{}, false
	}
	lease.remaining -= tokens
	lease.consumed += tokens
	state.totalLeaseAdmitted += tokens
	state.tracker.Observe(tokens, now)
	return AcquireResult{
		Allowed: true,
		Tokens:  tokens,
		Source:  SourceLease,
		LeaseID: lease.ID,
	}, true
}

func localCanConsumeLocked(state *keyState, tokens int64, now time.Time) bool {
	lease := state.lease
	return lease != nil &&
		tokens > 0 &&
		lease.remaining >= tokens &&
		now.Before(lease.ExpiresAt)
}

func (n *Node) clearLeaseIfMatches(state *keyState, id LeaseID) {
	state.mu.Lock()
	defer state.mu.Unlock()
	if state.lease != nil && state.lease.ID == id {
		state.lease = nil
	}
}
