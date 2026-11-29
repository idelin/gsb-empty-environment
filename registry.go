package dynamicfilter

import (
	"context"
	"errors"
	"fmt"
	"sort"
	"sync"
	"time"
)

var (
	ErrFilterExists           = errors.New("dynamicfilter: filter already registered")
	ErrUnknownFilter          = errors.New("dynamicfilter: unknown filter")
	ErrFilterSealed           = errors.New("dynamicfilter: filter is already complete")
	ErrTooManyBuildPartitions = errors.New("dynamicfilter: too many build partitions")
	ErrInvalidFilterConfig    = errors.New("dynamicfilter: invalid filter config")
	ErrMissingColumn          = errors.New("dynamicfilter: build report is missing a configured column")
	ErrUnexpectedColumn       = errors.New("dynamicfilter: build report contains an unexpected column")
	ErrColumnMismatch         = errors.New("dynamicfilter: build reports use different columns")
	ErrColumnTypeMismatch     = errors.New("dynamicfilter: build reports use different value types")
	ErrEmptyBuildPartitionID  = errors.New("dynamicfilter: empty build partition id")
	ErrNoBuildColumns         = errors.New("dynamicfilter: build report has no columns")
)

// FilterConfig configures one dynamic filter coordinated by a Registry.
type FilterConfig struct {
	ExpectedBuildPartitions int
	Keys                    []string
	WaitTimeout             time.Duration
	NullSafe                bool
	MaxDistinctValues       int
	MaxSizeBytes            int
}

// FilterOption mutates a FilterConfig during Register.
type FilterOption func(*FilterConfig)

// WithKeys declares the join-key columns. They are required when no build
// partitions are expected, because only then can an empty build produce a
// zero-I/O NONE domain without seeing a report.
func WithKeys(keys ...string) FilterOption {
	return func(config *FilterConfig) {
		config.Keys = append([]string(nil), keys...)
	}
}

// WithWaitTimeout sets the default probe wait timeout used by ScanFilter.
func WithWaitTimeout(timeout time.Duration) FilterOption {
	return func(config *FilterConfig) { config.WaitTimeout = timeout }
}

// WithNullSafe selects IS NOT DISTINCT FROM semantics.
func WithNullSafe(nullSafe bool) FilterOption {
	return func(config *FilterConfig) { config.NullSafe = nullSafe }
}

// WithMaxDistinctValues sets the per-column discrete-value widening limit.
func WithMaxDistinctValues(max int) FilterOption {
	return func(config *FilterConfig) { config.MaxDistinctValues = max }
}

// WithMaxSizeBytes sets the total serialized tuple-domain byte budget.
func WithMaxSizeBytes(max int) FilterOption {
	return func(config *FilterConfig) { config.MaxSizeBytes = max }
}

// Registry coordinates build-fragment reports and probe-side snapshots.
//
// The zero value is ready for use.
type Registry struct {
	mu      sync.RWMutex
	filters map[string]*filterState
}

// DynamicFilterRegistry is an alias for Registry.
type DynamicFilterRegistry = Registry

type filterState struct {
	mu sync.Mutex

	id     string
	config FilterConfig
	keys   []string
	types  map[string]ValueKind
	report map[string]TupleDomain

	complete  bool
	noMatches bool
	domains   TupleDomain
	done      chan struct{}
}

// NewRegistry creates an empty Registry.
func NewRegistry() *Registry {
	return &Registry{filters: make(map[string]*filterState)}
}

// NewDynamicFilterRegistry is an alias for NewRegistry.
func NewDynamicFilterRegistry() *Registry { return NewRegistry() }

// Register creates a filter that waits for expected build partitions.
func (r *Registry) Register(id string, expected int, opts ...FilterOption) error {
	config := FilterConfig{ExpectedBuildPartitions: expected}
	for _, option := range opts {
		if option != nil {
			option(&config)
		}
	}
	return r.RegisterWithConfig(id, config)
}

// RegisterWithConfig creates a filter from an explicit config.
func (r *Registry) RegisterWithConfig(id string, config FilterConfig) error {
	if r == nil {
		return fmt.Errorf("%w: nil registry", ErrInvalidFilterConfig)
	}
	if id == "" {
		return fmt.Errorf("%w: empty filter id", ErrInvalidFilterConfig)
	}
	if config.ExpectedBuildPartitions < 0 {
		return fmt.Errorf("%w: expected build partitions must be non-negative", ErrInvalidFilterConfig)
	}
	if config.WaitTimeout < 0 {
		return fmt.Errorf("%w: wait timeout must be non-negative", ErrInvalidFilterConfig)
	}
	seen := make(map[string]struct{}, len(config.Keys))
	for _, key := range config.Keys {
		if key == "" {
			return fmt.Errorf("%w: empty key column", ErrInvalidFilterConfig)
		}
		if _, ok := seen[key]; ok {
			return fmt.Errorf("%w: duplicate key column %q", ErrInvalidFilterConfig, key)
		}
		seen[key] = struct{}{}
	}
	config.Keys = append([]string(nil), config.Keys...)

	state := &filterState{
		id:     id,
		config: config,
		keys:   append([]string(nil), config.Keys...),
		types:  make(map[string]ValueKind),
		report: make(map[string]TupleDomain),
		done:   make(chan struct{}),
	}
	if config.ExpectedBuildPartitions == 0 {
		state.complete = true
		state.noMatches = true
		close(state.done)
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.filters == nil {
		r.filters = make(map[string]*filterState)
	}
	if _, exists := r.filters[id]; exists {
		return fmt.Errorf("%w: %s", ErrFilterExists, id)
	}
	r.filters[id] = state
	return nil
}

// Report records one build partition's join-key domain. Reporting the same
// partition id again before the barrier replaces its previous report. Reports
// after the barrier are rejected so an activated filter cannot change under a
// probe scan.
func (r *Registry) Report(id, partitionID string, domains TupleDomain) error {
	state, err := r.state(id)
	if err != nil {
		return err
	}
	return state.reportPartition(partitionID, domains)
}

// ReportBuild is an alias for Report.
func (r *Registry) ReportBuild(id, partitionID string, domains TupleDomain) error {
	return r.Report(id, partitionID, domains)
}

// ReportPartition is an alias for Report.
func (r *Registry) ReportPartition(id, partitionID string, domains TupleDomain) error {
	return r.Report(id, partitionID, domains)
}

func (state *filterState) reportPartition(partitionID string, domains TupleDomain) error {
	if partitionID == "" {
		return ErrEmptyBuildPartitionID
	}

	state.mu.Lock()
	defer state.mu.Unlock()
	if state.complete {
		if _, exists := state.report[partitionID]; !exists {
			return fmt.Errorf("%w: %s", ErrTooManyBuildPartitions, state.id)
		}
		return fmt.Errorf("%w: %s", ErrFilterSealed, state.id)
	}
	normalized, err := state.normalizeReportLocked(domains)
	if err != nil {
		return err
	}
	_, exists := state.report[partitionID]
	if !exists && len(state.report) >= state.config.ExpectedBuildPartitions {
		return fmt.Errorf("%w: %s", ErrTooManyBuildPartitions, state.id)
	}
	state.report[partitionID] = normalized
	if len(state.report) == state.config.ExpectedBuildPartitions {
		state.completeLocked()
	}
	return nil
}

func (state *filterState) normalizeReportLocked(domains TupleDomain) (TupleDomain, error) {
	copied := domains.Clone()
	if len(copied) == 0 {
		if len(state.config.Keys) == 0 {
			return nil, ErrNoBuildColumns
		}
		copied = make(TupleDomain, len(state.config.Keys))
		for _, key := range state.config.Keys {
			copied[key] = None(KindNull)
		}
	}
	reportKeys := copied.Columns()

	if len(state.config.Keys) > 0 {
		expected := state.expectedKeySet()
		for _, key := range state.config.Keys {
			if _, ok := copied[key]; !ok {
				return nil, fmt.Errorf("%w: %q", ErrMissingColumn, key)
			}
		}
		for _, key := range reportKeys {
			if _, ok := expected[key]; !ok {
				return nil, fmt.Errorf("%w: %q", ErrUnexpectedColumn, key)
			}
		}
	} else if len(state.keys) == 0 {
		state.keys = append([]string(nil), reportKeys...)
	} else if !equalStrings(state.keys, reportKeys) {
		return nil, fmt.Errorf("%w: expected %v, got %v", ErrColumnMismatch, state.keys, reportKeys)
	}

	out := make(TupleDomain, len(copied))
	for _, key := range state.keys {
		domain, ok := copied[key]
		if !ok {
			return nil, fmt.Errorf("%w: %q", ErrMissingColumn, key)
		}
		if !state.config.NullSafe {
			domain = domain.WithoutNull()
		}
		typ := domain.ValueType()
		if typ != KindNull {
			if existing, ok := state.types[key]; ok && existing != typ {
				return nil, fmt.Errorf("%w: column %q is %s and %s", ErrColumnTypeMismatch, key, existing, typ)
			}
			state.types[key] = typ
		}
		out[key] = domain
	}
	return out, nil
}

func (state *filterState) expectedKeySet() map[string]struct{} {
	out := make(map[string]struct{}, len(state.config.Keys))
	for _, key := range state.config.Keys {
		out[key] = struct{}{}
	}
	return out
}

func (state *filterState) completeLocked() {
	merged := make(TupleDomain, len(state.keys))
	partitionIDs := make([]string, 0, len(state.report))
	for partitionID := range state.report {
		partitionIDs = append(partitionIDs, partitionID)
	}
	sort.Strings(partitionIDs)
	for i, partitionID := range partitionIDs {
		report := state.report[partitionID]
		if i == 0 {
			merged = report.Clone()
			continue
		}
		merged = merged.Union(report)
	}
	merged = merged.Compact(state.config.MaxDistinctValues, state.config.MaxSizeBytes)
	state.domains = merged
	state.noMatches = merged.IsNone()
	state.complete = true
	close(state.done)
}

func equalStrings(a, b []string) bool {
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

func (r *Registry) state(id string) (*filterState, error) {
	if r == nil {
		return nil, ErrUnknownFilter
	}
	r.mu.RLock()
	state := r.filters[id]
	r.mu.RUnlock()
	if state == nil {
		return nil, fmt.Errorf("%w: %s", ErrUnknownFilter, id)
	}
	return state, nil
}

// Snapshot returns the current filter state without blocking.
func (r *Registry) Snapshot(id string) (Snapshot, error) {
	state, err := r.state(id)
	if err != nil {
		return Snapshot{}, err
	}
	return state.snapshot(), nil
}

// Wait blocks until the filter completes or ctx is done. A timeout or
// cancellation returns the still-pending snapshot with a nil error so the scan
// can proceed unfiltered. The filter itself is not disabled: a later Snapshot
// observes a late completion and filters remaining splits.
func (r *Registry) Wait(ctx context.Context, id string) (Snapshot, error) {
	state, err := r.state(id)
	if err != nil {
		return Snapshot{}, err
	}
	if ctx == nil {
		ctx = context.Background()
	}
	select {
	case <-state.done:
	case <-ctx.Done():
	}
	return state.snapshot(), nil
}

// WaitTimeout waits for at most timeout. A non-positive timeout is a
// non-blocking Snapshot.
func (r *Registry) WaitTimeout(id string, timeout time.Duration) (Snapshot, error) {
	if timeout <= 0 {
		return r.Snapshot(id)
	}
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()
	return r.Wait(ctx, id)
}

// WaitFor is a convenience form that returns a pending snapshot for unknown
// filters instead of an error.
func (r *Registry) WaitFor(id string, timeout time.Duration) Snapshot {
	snapshot, err := r.WaitTimeout(id, timeout)
	if err != nil {
		return Snapshot{ID: id}
	}
	return snapshot
}

func (state *filterState) snapshot() Snapshot {
	state.mu.Lock()
	defer state.mu.Unlock()
	return Snapshot{
		ID:        state.id,
		Complete:  state.complete,
		NoMatches: state.noMatches,
		Domains:   state.domains.Clone(),
		Received:  len(state.report),
		Expected:  state.config.ExpectedBuildPartitions,
	}
}

// Snapshot is an immutable view of a dynamic filter at one instant.
type Snapshot struct {
	ID        string
	Complete  bool
	NoMatches bool
	Domains   TupleDomain
	Received  int
	Expected  int
}

// PruningActive reports whether the build barrier has completed. A completed
// empty build is active and can skip all splits.
func (s Snapshot) PruningActive() bool { return s.Complete }

// PruneSplit returns a safe decision for this snapshot. Pending filters never
// prune.
func (s Snapshot) PruneSplit(stats SplitStats) Decision {
	if !s.Complete {
		return Decision{Reason: PruneReasonPending}
	}
	if s.NoMatches {
		return Decision{Prune: true, Reason: PruneReasonEmptyBuild}
	}
	return s.Domains.PruneSplit(stats)
}

// ShouldPrune is the boolean form of PruneSplit.
func (s Snapshot) ShouldPrune(stats SplitStats) bool {
	return s.PruneSplit(stats).Prune
}

// Prune evaluates the current registry state for one split. A pending filter
// returns Prune=false.
func (r *Registry) Prune(id string, stats SplitStats) (Decision, error) {
	snapshot, err := r.Snapshot(id)
	if err != nil {
		return Decision{}, err
	}
	return snapshot.PruneSplit(stats), nil
}

// PruneMany evaluates multiple dynamic filters as a conjunction. Any completed
// filter that rules out the split prunes it; pending filters contribute no
// restriction. This is the probe-side intersection used for multi-join
// cascades.
func (r *Registry) PruneMany(ids []string, stats SplitStats) (Decision, error) {
	var combined TupleDomain
	haveFilter := false
	for _, id := range ids {
		snapshot, err := r.Snapshot(id)
		if err != nil {
			return Decision{}, err
		}
		if !snapshot.Complete {
			continue
		}
		if snapshot.NoMatches {
			return Decision{Prune: true, Reason: PruneReasonEmptyBuild}, nil
		}
		if !haveFilter {
			combined = snapshot.Domains.Clone()
			haveFilter = true
		} else {
			combined = combined.Intersect(snapshot.Domains)
		}
	}
	if !haveFilter {
		return Decision{Reason: PruneReasonPending}, nil
	}
	return combined.PruneSplit(stats), nil
}

// PruneWithFilters is an alias for PruneMany.
func (r *Registry) PruneWithFilters(ids []string, stats SplitStats) (Decision, error) {
	return r.PruneMany(ids, stats)
}

// ScanFilter is a probe-scan view of one dynamic filter. It is safe for
// concurrent use.
type ScanFilter struct {
	registry    *Registry
	id          string
	waitTimeout time.Duration
}

// ScanFilter returns a probe-scan handle for id.
func (r *Registry) ScanFilter(id string) (*ScanFilter, error) {
	state, err := r.state(id)
	if err != nil {
		return nil, err
	}
	state.mu.Lock()
	timeout := state.config.WaitTimeout
	state.mu.Unlock()
	return &ScanFilter{registry: r, id: id, waitTimeout: timeout}, nil
}

// ID returns the filter identifier.
func (f *ScanFilter) ID() string { return f.id }

// Wait waits using the caller's context.
func (f *ScanFilter) Wait(ctx context.Context) (Snapshot, error) {
	return f.registry.Wait(ctx, f.id)
}

// WaitDefault waits up to the configured dynamicFilteringWaitTimeout and then
// releases the scan. A non-positive timeout never blocks.
func (f *ScanFilter) WaitDefault() Snapshot {
	snapshot, err := f.registry.WaitTimeout(f.id, f.waitTimeout)
	if err != nil {
		return Snapshot{ID: f.id}
	}
	return snapshot
}

// Snapshot returns the latest state, including late build arrivals.
func (f *ScanFilter) Snapshot() Snapshot {
	snapshot, err := f.registry.Snapshot(f.id)
	if err != nil {
		return Snapshot{ID: f.id}
	}
	return snapshot
}

// Prune evaluates the latest state for a remaining split.
func (f *ScanFilter) Prune(stats SplitStats) Decision {
	decision, err := f.registry.Prune(f.id, stats)
	if err != nil || !decision.Prune {
		return Decision{Reason: decision.Reason}
	}
	return decision
}

// ShouldPrune is the boolean form of Prune.
func (f *ScanFilter) ShouldPrune(stats SplitStats) bool {
	return f.Prune(stats).Prune
}
