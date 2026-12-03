package adaptiveplan

import (
	"container/list"
	"errors"
	"fmt"
	"sort"
	"sync"
	"time"
)

var (
	// ErrInvalidStatement indicates a statement lacks a stable key.
	ErrInvalidStatement = errors.New("adaptiveplan: invalid statement")
	// ErrSlotNotFound indicates an observation references an evicted/unknown slot.
	ErrSlotNotFound = errors.New("adaptiveplan: plan slot not found")
	// ErrQuotaExceeded indicates one slot is larger than the configured quota.
	ErrQuotaExceeded = errors.New("adaptiveplan: plan slot exceeds memory quota")
)

// Option configures a Cache.
type Option func(*Cache)

// WithPlanner replaces the default cost-based planner.
func WithPlanner(planner Planner) Option {
	return func(c *Cache) {
		if planner != nil {
			c.planner = planner
		}
	}
}

// InvalidationType identifies the source of a cache invalidation generation.
type InvalidationType string

const (
	InvalidationRuntimeFeedback InvalidationType = "runtime_feedback"
	InvalidationStatsUpdated    InvalidationType = "stats_updated"
	InvalidationSchemaChanged   InvalidationType = "schema_changed"
	InvalidationManual          InvalidationType = "manual"
)

// InvalidationRecord is an immutable audit entry for a generation transition.
type InvalidationRecord struct {
	Generation     uint64           `json:"generation"`
	Type           InvalidationType `json:"type"`
	StatementKey   string           `json:"statement_key,omitempty"`
	Table          string           `json:"table,omitempty"`
	SlotKey        string           `json:"slot_key,omitempty"`
	RemovedSlots   int              `json:"removed_slots,omitempty"`
	Reason         string           `json:"reason,omitempty"`
	DeviationRatio float64          `json:"deviation_ratio,omitempty"`
	ObservedCost   float64          `json:"observed_cost,omitempty"`
	At             time.Time        `json:"at"`
}

// InvalidationEvent is a statistics, schema or manual cache invalidation event.
type InvalidationEvent struct {
	Type         InvalidationType
	Table        string
	StatementKey string
	Reason       string
	At           time.Time
}

// ExecutionReport is runtime feedback for a routed plan slot.
type ExecutionReport struct {
	PlanKey              string
	EstimatedScannedRows int64
	ActualScannedRows    int64
	ReturnedRows         int64
	Cost                 float64
	Duration             time.Duration
	At                   time.Time
}

// DegradationDecision describes whether an observation crossed invalidation gates.
type DegradationDecision struct {
	Recorded          bool
	Generation        uint64
	PlanKey           string
	Bucket            SelectivityBucket
	DeviationRatio    float64
	DeviationExceeded bool
	Cost              float64
	CostLimit         float64
	CostExceeded      bool
	FallbackBucket    SelectivityBucket
	Reason            string
}

// RouteDecision is the result of adaptive routing.
type RouteDecision struct {
	StatementKey   string
	SlotKey        string
	Bucket         SelectivityBucket
	SelectedBucket SelectivityBucket
	Plan           *Plan
	Report         StabilityReport
	CacheHit       bool
	Created        bool
	Fallback       bool
	RoutedAt       time.Time
}

// CacheSnapshot is a consistent read-only cache view.
type CacheSnapshot struct {
	Generation       uint64
	UsedMemoryBytes  int64
	MaxMemoryBytes   int64
	MaxPlanSlots     int
	StatementCount   int
	SlotCount        int
	Evictions        int64
	TableGenerations map[string]uint64
	Invalidations    []InvalidationRecord
}

// SlotInfo is a safe inspection copy of one plan slot.
type SlotInfo struct {
	Key                    string
	StatementKey           string
	Bucket                 SelectivityBucket
	Plan                   Plan
	Feedback               Feedback
	Hits                   int64
	WeightBytes            int64
	CreatedAt              time.Time
	LastUsedAt             time.Time
	InvalidationGeneration uint64
}

type statementState struct {
	statement Statement
	slots     map[SelectivityBucket]*PlanSlot
}

// PlanSlot is one cached plan and its feedback.
type PlanSlot struct {
	Key                    string
	StatementKey           string
	Bucket                 SelectivityBucket
	Plan                   *Plan
	Feedback               Feedback
	Hits                   int64
	Weight                 int64
	CreatedAt              time.Time
	LastUsedAt             time.Time
	InvalidationGeneration uint64
	lruElement             *list.Element
}

// Cache is a goroutine-safe adaptive plan cache.
type Cache struct {
	cfg     Config
	stats   *Statistics
	planner Planner

	mu               sync.RWMutex
	statements       map[string]*statementState
	slots            map[string]*PlanSlot
	lru              *list.List
	usedBytes        int64
	evictions        int64
	nextGeneration   uint64
	tableGenerations map[string]uint64
	invalidations    []InvalidationRecord
}

// NewCache creates an adaptive cache. A nil statistics registry is replaced by
// an empty one.
func NewCache(stats *Statistics, cfg Config, options ...Option) *Cache {
	effectiveConfig := cfg.withDefaults()
	cache := &Cache{
		cfg:              effectiveConfig,
		stats:            stats,
		planner:          NewDefaultPlanner(),
		statements:       make(map[string]*statementState),
		slots:            make(map[string]*PlanSlot),
		lru:              list.New(),
		tableGenerations: make(map[string]uint64),
	}
	if cache.stats == nil {
		cache.stats = NewStatistics()
	}
	for _, option := range options {
		option(cache)
	}
	return cache
}

// Statistics returns the statistics registry used by the cache.
func (c *Cache) Statistics() *Statistics {
	return c.stats
}

// Route estimates selectivity, runs the stability check and returns a cached or
// newly planned slot for the binding.
func (c *Cache) Route(statement Statement, bindings Bindings) (*RouteDecision, error) {
	if err := validateStatement(statement); err != nil {
		return nil, err
	}

	estimate, estimates, err := c.stats.Selectivity(statement, bindings)
	if err != nil {
		return nil, err
	}

	skewRatio := 0.0
	tableRows := c.cfg.DefaultTableRows
	for _, estimateColumn := range estimates {
		if estimateColumn.SkewRatio > skewRatio {
			skewRatio = estimateColumn.SkewRatio
		}
		if estimateColumn.TotalRows > tableRows {
			tableRows = estimateColumn.TotalRows
		}
	}
	for _, table := range statement.Tables {
		if rows := c.stats.TableRows(table); rows > tableRows {
			tableRows = rows
		}
	}

	routedAt := c.now()

	c.mu.Lock()
	defer c.mu.Unlock()

	state := c.statements[statement.Key]
	if state == nil {
		state = &statementState{
			statement: statement,
			slots:     make(map[SelectivityBucket]*PlanSlot),
		}
		c.statements[statement.Key] = state
	} else {
		state.statement = statement
	}

	rangeBucket, _ := c.cfg.BucketRange(estimate)
	rangeSlot := state.slots[rangeBucket]
	var rangeFeedback *Feedback
	if rangeSlot != nil {
		rangeFeedback = &rangeSlot.Feedback
	}

	observedBuckets := make([]SelectivityBucket, 0, len(state.slots))
	for bucket := range state.slots {
		observedBuckets = append(observedBuckets, bucket)
	}

	report := CheckPlanStability(StabilityInput{
		Range:              estimate,
		TableRows:          tableRows,
		Feedback:           rangeFeedback,
		HistogramSkewRatio: skewRatio,
		ObservedBuckets:    observedBuckets,
		Config:             c.cfg,
	})

	targetBucket := rangeBucket
	fallback := false
	if rangeSlot != nil && !report.PlanStable {
		fallback = true
		targetBucket = report.RouteBucket
		if bucketRank(targetBucket) <= bucketRank(rangeBucket) {
			targetBucket = NextBucket(rangeBucket)
		}
		for state.slots[targetBucket] != nil &&
			state.slots[targetBucket].Feedback.Degraded &&
			bucketRank(targetBucket) < bucketRank(BucketHigh) {
			targetBucket = NextBucket(targetBucket)
		}
	}

	slot := state.slots[targetBucket]
	if slot != nil && slot.Feedback.Degraded {
		c.removeSlotLocked(slot)
		slot = nil
	}

	created := false
	if slot == nil {
		plan, planErr := c.planner.Plan(PlanRequest{
			Statement:  statement,
			Bindings:   bindings,
			Estimate:   estimate,
			Bucket:     targetBucket,
			TableRows:  tableRows,
			Generation: c.nextGeneration,
			Now:        routedAt,
		})
		if planErr != nil {
			return nil, fmt.Errorf("adaptiveplan: plan statement %q: %w", statement.Key, planErr)
		}
		if plan == nil {
			return nil, fmt.Errorf("adaptiveplan: planner returned nil plan for %q", statement.Key)
		}

		plan.StatementKey = statement.Key
		plan.Bucket = targetBucket
		if plan.Key == "" {
			plan.Key = SlotKey(statement.Key, targetBucket)
		}
		if plan.Table == "" {
			plan.Table = PrimaryTable(statement)
		}
		if plan.CreatedAt.IsZero() {
			plan.CreatedAt = routedAt
		}

		slot = &PlanSlot{
			Key:          plan.Key,
			StatementKey: statement.Key,
			Bucket:       targetBucket,
			Plan:         plan,
			Weight:       c.slotWeight(plan, nil),
			CreatedAt:    routedAt,
			LastUsedAt:   routedAt,
		}
		state.slots[targetBucket] = slot
		c.slots[slot.Key] = slot
		c.usedBytes += slot.Weight
		slot.lruElement = c.lru.PushFront(slot)
		c.evictLocked()

		if _, retained := c.slots[slot.Key]; !retained {
			return nil, fmt.Errorf("%w: slot %s weight %d", ErrQuotaExceeded, slot.Key, slot.Weight)
		}
		created = true
	} else {
		c.touchLocked(slot, routedAt)
		slot.Hits++
	}

	return &RouteDecision{
		StatementKey:   statement.Key,
		SlotKey:        slot.Key,
		Bucket:         rangeBucket,
		SelectedBucket: targetBucket,
		Plan:           slot.Plan,
		Report:         report,
		CacheHit:       !created,
		Created:        created,
		Fallback:       fallback,
		RoutedAt:       routedAt,
	}, nil
}

// Observe records actual runtime cardinality/cost feedback and may record a
// plan invalidation generation.
func (c *Cache) Observe(report ExecutionReport) (*DegradationDecision, error) {
	if report.PlanKey == "" {
		return nil, errors.New("adaptiveplan: execution report requires PlanKey")
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	slot := c.slots[report.PlanKey]
	if slot == nil {
		return nil, fmt.Errorf("%w: %s", ErrSlotNotFound, report.PlanKey)
	}

	observedAt := report.At
	if observedAt.IsZero() {
		observedAt = c.now()
	}
	estimatedRows := report.EstimatedScannedRows
	if estimatedRows <= 0 {
		estimatedRows = slot.Plan.EstimatedScannedRows
	}
	deviation := deviationRatio(float64(report.ActualScannedRows), float64(estimatedRows))

	slot.Feedback.Observe(RuntimeSample{
		At:                   observedAt,
		EstimatedScannedRows: estimatedRows,
		ActualScannedRows:    report.ActualScannedRows,
		ReturnedRows:         report.ReturnedRows,
		Cost:                 report.Cost,
		Duration:             report.Duration,
		DeviationRatio:       deviation,
	}, c.cfg.FeedbackHistorySize)
	c.touchLocked(slot, observedAt)

	cost := report.Cost
	if cost == 0 {
		// Cost reports are expected in planner cost units; keep a deterministic
		// scanned-row fallback for callers that only supply cardinality.
		cost = float64(report.ActualScannedRows)
	}
	deviationExceeded := deviation > c.cfg.DeviationRatioThreshold
	costExceeded := cost > c.cfg.SafeFallbackCostLimit

	decision := &DegradationDecision{
		PlanKey:           slot.Key,
		Bucket:            slot.Bucket,
		DeviationRatio:    deviation,
		DeviationExceeded: deviationExceeded,
		Cost:              cost,
		CostLimit:         c.cfg.SafeFallbackCostLimit,
		CostExceeded:      costExceeded,
		FallbackBucket:    NextBucket(slot.Bucket),
	}

	if deviationExceeded && costExceeded {
		c.nextGeneration++
		generation := c.nextGeneration
		record := InvalidationRecord{
			Generation:     generation,
			Type:           InvalidationRuntimeFeedback,
			StatementKey:   slot.StatementKey,
			Table:          slot.Plan.Table,
			SlotKey:        slot.Key,
			Reason:         "scan deviation and cost exceeded safety gates",
			DeviationRatio: deviation,
			ObservedCost:   cost,
			At:             observedAt,
		}
		c.invalidations = append(c.invalidations, record)
		slot.InvalidationGeneration = generation
		slot.Feedback.Degraded = true
		slot.Feedback.DegradationGeneration = generation
		decision.Recorded = true
		decision.Generation = generation
		decision.Reason = record.Reason
	} else if deviationExceeded {
		decision.Reason = "scan deviation exceeded threshold; stability feedback will reroute"
	} else {
		decision.Reason = "runtime feedback within stability bounds"
	}

	c.reconcileWeightLocked(slot)
	return decision, nil
}

// HandleEvent atomically evicts all slots matching a table or statement event.
// The entire matching set is removed under one write lock.
func (c *Cache) HandleEvent(event InvalidationEvent) InvalidationRecord {
	if event.Type == "" {
		event.Type = InvalidationManual
	}
	if event.At.IsZero() {
		event.At = c.now()
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	c.nextGeneration++
	record := InvalidationRecord{
		Generation:   c.nextGeneration,
		Type:         event.Type,
		Table:        event.Table,
		StatementKey: event.StatementKey,
		Reason:       event.Reason,
		At:           event.At,
	}

	if event.StatementKey != "" {
		if state := c.statements[event.StatementKey]; state != nil {
			for _, slot := range state.slots {
				c.removeSlotLocked(slot)
				record.RemovedSlots++
			}
			delete(c.statements, event.StatementKey)
		}
	} else if event.Table != "" {
		for statementKey, state := range c.statements {
			if !statementReferencesTable(state.statement, event.Table) {
				continue
			}
			for _, slot := range state.slots {
				c.removeSlotLocked(slot)
				record.RemovedSlots++
			}
			delete(c.statements, statementKey)
		}
		c.tableGenerations[event.Table] = record.Generation
	}

	c.invalidations = append(c.invalidations, record)
	return record
}

// InvalidateTable is a convenience wrapper for a table-level event.
func (c *Cache) InvalidateTable(table string, eventType InvalidationType, reason string) InvalidationRecord {
	return c.HandleEvent(InvalidationEvent{
		Type:   eventType,
		Table:  table,
		Reason: reason,
	})
}

// InvalidateStatement is a convenience wrapper for a statement-level event.
func (c *Cache) InvalidateStatement(statementKey string, eventType InvalidationType, reason string) InvalidationRecord {
	return c.HandleEvent(InvalidationEvent{
		Type:         eventType,
		StatementKey: statementKey,
		Reason:       reason,
	})
}

// Snapshot returns a consistent copy of cache accounting and audit records.
func (c *Cache) Snapshot() CacheSnapshot {
	c.mu.RLock()
	defer c.mu.RUnlock()

	tableGenerations := make(map[string]uint64, len(c.tableGenerations))
	for table, generation := range c.tableGenerations {
		tableGenerations[table] = generation
	}
	invalidations := append([]InvalidationRecord(nil), c.invalidations...)

	return CacheSnapshot{
		Generation:       c.nextGeneration,
		UsedMemoryBytes:  c.usedBytes,
		MaxMemoryBytes:   c.cfg.MaxMemoryBytes,
		MaxPlanSlots:     c.cfg.MaxPlanSlots,
		StatementCount:   len(c.statements),
		SlotCount:        len(c.slots),
		Evictions:        c.evictions,
		TableGenerations: tableGenerations,
		Invalidations:    invalidations,
	}
}

// InspectSlot returns a copy of one slot.
func (c *Cache) InspectSlot(key string) (SlotInfo, bool) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	slot := c.slots[key]
	if slot == nil {
		return SlotInfo{}, false
	}
	return SlotInfo{
		Key:                    slot.Key,
		StatementKey:           slot.StatementKey,
		Bucket:                 slot.Bucket,
		Plan:                   *slot.Plan,
		Feedback:               slot.Feedback,
		Hits:                   slot.Hits,
		WeightBytes:            slot.Weight,
		CreatedAt:              slot.CreatedAt,
		LastUsedAt:             slot.LastUsedAt,
		InvalidationGeneration: slot.InvalidationGeneration,
	}, true
}

// SlotKeys returns all current slot keys in sorted order.
func (c *Cache) SlotKeys() []string {
	c.mu.RLock()
	defer c.mu.RUnlock()
	keys := make([]string, 0, len(c.slots))
	for key := range c.slots {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return keys
}

func (c *Cache) now() time.Time {
	if c.cfg.Now != nil {
		return c.cfg.Now()
	}
	return time.Now()
}

func validateStatement(statement Statement) error {
	if statement.Key == "" {
		return fmt.Errorf("%w: statement key is empty", ErrInvalidStatement)
	}
	return nil
}

func statementReferencesTable(statement Statement, table string) bool {
	for _, referenced := range statement.Tables {
		if referenced == table {
			return true
		}
	}
	for _, parameter := range statement.Parameters {
		if parameter.Table == table {
			return true
		}
	}
	return false
}

func (c *Cache) slotWeight(plan *Plan, feedback *Feedback) int64 {
	weight := int64(192)
	if plan != nil {
		weight += plan.MemoryBytes()
	}
	if feedback != nil {
		weight += feedback.MemoryBytes()
	}
	return weight
}

func (c *Cache) reconcileWeightLocked(slot *PlanSlot) {
	newWeight := c.slotWeight(slot.Plan, &slot.Feedback)
	c.usedBytes += newWeight - slot.Weight
	slot.Weight = newWeight
	c.evictLocked()
}

func (c *Cache) touchLocked(slot *PlanSlot, at time.Time) {
	if slot.lruElement != nil {
		c.lru.MoveToFront(slot.lruElement)
	}
	slot.LastUsedAt = at
}

func (c *Cache) evictLocked() {
	for c.lru.Len() > 0 &&
		(c.usedBytes > c.cfg.MaxMemoryBytes || c.lru.Len() > c.cfg.MaxPlanSlots) {
		element := c.lru.Back()
		slot, ok := element.Value.(*PlanSlot)
		if !ok || slot == nil {
			c.lru.Remove(element)
			continue
		}
		c.removeSlotLocked(slot)
		c.evictions++
	}
}

func (c *Cache) removeSlotLocked(slot *PlanSlot) {
	if slot == nil {
		return
	}
	if slot.lruElement != nil {
		c.lru.Remove(slot.lruElement)
		slot.lruElement = nil
	}
	delete(c.slots, slot.Key)
	c.usedBytes -= slot.Weight
	if c.usedBytes < 0 {
		c.usedBytes = 0
	}

	state := c.statements[slot.StatementKey]
	if state != nil {
		delete(state.slots, slot.Bucket)
		if len(state.slots) == 0 {
			delete(c.statements, slot.StatementKey)
		}
	}
}
