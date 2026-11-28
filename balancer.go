package xdsbalancer

import (
	"context"
	"fmt"
	"math"
	"sort"
	"strconv"
	"sync"
	"time"
)

// LocalityConfig is a weighted locality containing ring-hashed endpoints.
type LocalityConfig struct {
	Name      string
	Weight    int
	Endpoints []Endpoint
}

// WeightedTargetConfig is a weighted group of localities.
type WeightedTargetConfig struct {
	Name       string
	Weight     int
	Localities []LocalityConfig
}

// PriorityConfig is one failover priority containing weighted targets.
type PriorityConfig struct {
	Name            string
	WeightedTargets []WeightedTargetConfig
}

// HierarchicalConfig describes the complete priority -> weighted_target ->
// locality -> ring_hash hierarchy.
type HierarchicalConfig struct {
	Priorities             []PriorityConfig
	OverprovisioningFactor float64
	RingHash               RingHashConfig
	OutlierDetector        *OutlierDetector
	CircuitBreaker         *CircuitBreaker
}

// PickResult describes both the selected endpoint and its hierarchy path.
type PickResult struct {
	Endpoint      Endpoint
	Priority      string
	PriorityIndex int
	Target        string
	Locality      string
	Degraded      bool
}

type endpointState struct {
	endpoint Endpoint
	locality *localityState
}

type localityState struct {
	name        string
	weight      int
	ring        *RingHash
	endpointIDs []string
}

type targetState struct {
	name       string
	weight     int
	localities []*localityState
}

type priorityState struct {
	name      string
	targets   []*targetState
	endpoints []*endpointState
}

// HierarchicalBalancer is safe for concurrent picks and health updates.
type HierarchicalBalancer struct {
	mu             sync.RWMutex
	overprovision  float64
	priorities     []*priorityState
	endpoints      map[string]*endpointState
	outlier        *OutlierDetector
	circuitBreaker *CircuitBreaker
}

// NewHierarchicalBalancer validates and builds a complete hierarchy.
func NewHierarchicalBalancer(cfg HierarchicalConfig) (*HierarchicalBalancer, error) {
	factor := cfg.OverprovisioningFactor
	if factor <= 0 || math.IsNaN(factor) || math.IsInf(factor, 0) {
		factor = DefaultOverprovisioningFactor
	}
	if cfg.RingHash.MinRingSize <= 0 {
		cfg.RingHash.MinRingSize = DefaultMinRingSize
	}
	if cfg.RingHash.MaxRingSize <= 0 {
		cfg.RingHash.MaxRingSize = DefaultMaxRingSize
	}

	balancer := &HierarchicalBalancer{
		overprovision:  factor,
		endpoints:      make(map[string]*endpointState),
		outlier:        cfg.OutlierDetector,
		circuitBreaker: cfg.CircuitBreaker,
	}
	if cfg.RingHash.MaxRingSize < cfg.RingHash.MinRingSize {
		return nil, fmt.Errorf("%w: max ring size %d is smaller than min ring size %d", ErrInvalidConfiguration, cfg.RingHash.MaxRingSize, cfg.RingHash.MinRingSize)
	}

	for priorityIndex, priorityCfg := range cfg.Priorities {
		priority := &priorityState{name: defaultName(priorityCfg.Name, "P"+strconv.Itoa(priorityIndex))}
		for targetIndex, targetCfg := range priorityCfg.WeightedTargets {
			target := &targetState{
				name:   defaultName(targetCfg.Name, fmt.Sprintf("target-%d", targetIndex)),
				weight: positiveWeight(targetCfg.Weight),
			}
			for localityIndex, localityCfg := range targetCfg.Localities {
				locality := &localityState{
					name:   defaultName(localityCfg.Name, fmt.Sprintf("locality-%d", localityIndex)),
					weight: positiveWeight(localityCfg.Weight),
				}
				ringEndpoints := make([]RingEndpoint, 0, len(localityCfg.Endpoints))
				for endpointIndex, endpointCfg := range localityCfg.Endpoints {
					id := endpointCfg.effectiveID()
					if id == "" {
						return nil, fmt.Errorf("%w: priority %q target %q locality %q endpoint %d has no ID or address", ErrInvalidConfiguration, priority.name, target.name, locality.name, endpointIndex)
					}
					if _, exists := balancer.endpoints[id]; exists {
						return nil, fmt.Errorf("%w: duplicate endpoint ID %q", ErrInvalidConfiguration, id)
					}
					endpointCfg.ID = id
					if endpointCfg.Weight <= 0 {
						endpointCfg.Weight = 1
					}
					endpointCfg.Health = NormalizeHealth(endpointCfg.Health)
					state := &endpointState{
						endpoint: endpointCfg.Clone(),
						locality: locality,
					}
					balancer.endpoints[id] = state
					priority.endpoints = append(priority.endpoints, state)
					locality.endpointIDs = append(locality.endpointIDs, id)
					ringEndpoints = append(ringEndpoints, RingEndpoint{
						ID:      id,
						Address: endpointCfg.Address,
						Weight:  endpointCfg.Weight,
						Health:  endpointCfg.Health,
						Ejected: endpointCfg.Ejected,
						HashKey: id,
					})
				}
				ringCfg := cfg.RingHash
				ringCfg.Endpoints = ringEndpoints
				ring, err := NewRingHash(ringCfg)
				if err != nil {
					return nil, fmt.Errorf("priority %q target %q locality %q: %w", priority.name, target.name, locality.name, err)
				}
				locality.ring = ring
				target.localities = append(target.localities, locality)
			}
			priority.targets = append(priority.targets, target)
		}
		balancer.priorities = append(balancer.priorities, priority)
	}

	if balancer.outlier != nil {
		ids := make([]string, 0, len(balancer.endpoints))
		for id := range balancer.endpoints {
			ids = append(ids, id)
		}
		sort.Strings(ids)
		balancer.outlier.RegisterHosts(ids)
	}
	return balancer, nil
}

// NewBalancer is an alias for NewHierarchicalBalancer.
func NewBalancer(cfg HierarchicalConfig) (*HierarchicalBalancer, error) {
	return NewHierarchicalBalancer(cfg)
}

func defaultName(value, fallback string) string {
	if value == "" {
		return fallback
	}
	return value
}

func positiveWeight(weight int) int {
	if weight <= 0 {
		return 1
	}
	return weight
}

// OverprovisioningFactor returns the effective priority factor.
func (b *HierarchicalBalancer) OverprovisioningFactor() float64 {
	b.mu.RLock()
	defer b.mu.RUnlock()
	return b.overprovision
}

// OutlierDetector returns the configured detector, if any.
func (b *HierarchicalBalancer) OutlierDetector() *OutlierDetector {
	return b.outlier
}

// CircuitBreaker returns the configured request breaker, if any.
func (b *HierarchicalBalancer) CircuitBreaker() *CircuitBreaker {
	return b.circuitBreaker
}

// Plan computes the current priority traffic split, treating ejected endpoints
// as unavailable.
func (b *HierarchicalBalancer) Plan() []PriorityAllocation {
	return b.PlanAt(time.Now())
}

// PlanAt is Plan with an explicit clock for deterministic tests.
func (b *HierarchicalBalancer) PlanAt(now time.Time) []PriorityAllocation {
	b.mu.RLock()
	defer b.mu.RUnlock()
	return ComputePriorityAllocation(b.priorityHealthLocked(now), b.overprovision)
}

func (b *HierarchicalBalancer) priorityHealthLocked(now time.Time) []PriorityHealth {
	health := make([]PriorityHealth, 0, len(b.priorities))
	for _, priority := range b.priorities {
		item := PriorityHealth{Name: priority.name}
		for _, endpoint := range priority.endpoints {
			item.Total++
			if b.endpointEjectedLocked(endpoint, now) {
				continue
			}
			switch NormalizeHealth(endpoint.endpoint.Health) {
			case HealthHealthy:
				item.Healthy++
			case HealthDegraded:
				item.Degraded++
			}
		}
		health = append(health, item)
	}
	return health
}

func (b *HierarchicalBalancer) endpointEjectedLocked(endpoint *endpointState, now time.Time) bool {
	if endpoint.endpoint.Ejected {
		return true
	}
	return b.outlier != nil && b.outlier.IsEjected(endpoint.endpoint.ID, now)
}

type trafficSegment struct {
	priorityIndex int
	degraded      bool
	fraction      float64
}

func segmentsFor(allocations []PriorityAllocation) []trafficSegment {
	segments := make([]trafficSegment, 0, len(allocations)*2)
	for i, allocation := range allocations {
		if allocation.HealthyFraction > floatEpsilon {
			segments = append(segments, trafficSegment{
				priorityIndex: i,
				fraction:      allocation.HealthyFraction,
			})
		}
	}
	for i, allocation := range allocations {
		if allocation.DegradedFraction > floatEpsilon {
			segments = append(segments, trafficSegment{
				priorityIndex: i,
				degraded:      true,
				fraction:      allocation.DegradedFraction,
			})
		}
	}
	return segments
}

func hashFraction(hash uint64) float64 {
	return float64(hash>>11) / float64(uint64(1)<<53)
}

func saltHash(hash uint64, salt string) uint64 {
	var buffer [16]byte
	for i := 0; i < 8; i++ {
		buffer[i] = byte(hash >> (uint(i) * 8))
	}
	return XXHash64(append(buffer[:8], salt...))
}

// Pick selects an endpoint for key at the current time.
func (b *HierarchicalBalancer) Pick(key string) (PickResult, error) {
	return b.PickAt(key, time.Now())
}

// PickAt selects an endpoint using an explicit clock.
func (b *HierarchicalBalancer) PickAt(key string, now time.Time) (PickResult, error) {
	b.mu.RLock()
	defer b.mu.RUnlock()
	return b.pickLocked(key, now)
}

func (b *HierarchicalBalancer) pickLocked(key string, now time.Time) (PickResult, error) {
	allocations := ComputePriorityAllocation(b.priorityHealthLocked(now), b.overprovision)
	segments := segmentsFor(allocations)
	if len(segments) == 0 {
		return PickResult{}, ErrNoEndpoint
	}

	keyHash := XXHash64String(key)
	position := hashFraction(saltHash(keyHash, "priority"))
	selected := 0
	cursor := 0.0
	for i, segment := range segments {
		cursor += segment.fraction
		if position <= cursor+floatEpsilon {
			selected = i
			break
		}
		if i == len(segments)-1 {
			selected = i
		}
	}

	order := make([]int, 0, len(segments))
	order = append(order, selected)
	for i, segment := range segments {
		if i != selected && !segment.degraded {
			order = append(order, i)
		}
	}
	for i, segment := range segments {
		if i != selected && segment.degraded {
			order = append(order, i)
		}
	}

	for _, segmentIndex := range order {
		segment := segments[segmentIndex]
		if segment.priorityIndex >= len(b.priorities) {
			continue
		}
		result, ok := b.pickInPriorityLocked(b.priorities[segment.priorityIndex], segment.priorityIndex, segment.degraded, key, keyHash, now)
		if ok {
			return result, nil
		}
	}

	// Health may have changed between planning and lookup. As a final
	// availability fallback, try every priority and both serving classes.
	for priorityIndex, priority := range b.priorities {
		if result, ok := b.pickInPriorityLocked(priority, priorityIndex, false, key, keyHash, now); ok {
			return result, nil
		}
		if result, ok := b.pickInPriorityLocked(priority, priorityIndex, true, key, keyHash, now); ok {
			return result, nil
		}
	}
	return PickResult{}, ErrNoHealthyEndpoint
}

func (b *HierarchicalBalancer) pickInPriorityLocked(priority *priorityState, priorityIndex int, degraded bool, key string, keyHash uint64, now time.Time) (PickResult, bool) {
	weights := make([]int, 0, len(priority.targets))
	for _, target := range priority.targets {
		if b.targetViableLocked(target, degraded, now) {
			weights = append(weights, target.weight)
		} else {
			weights = append(weights, 0)
		}
	}
	order := weightedOrder(weights, saltHash(keyHash, "target"))
	for _, targetIndex := range order {
		target := priority.targets[targetIndex]
		if result, ok := b.pickInTargetLocked(target, priorityIndex, degraded, key, keyHash, now); ok {
			return result, true
		}
	}
	return PickResult{}, false
}

func (b *HierarchicalBalancer) pickInTargetLocked(target *targetState, priorityIndex int, degraded bool, key string, keyHash uint64, now time.Time) (PickResult, bool) {
	weights := make([]int, 0, len(target.localities))
	for _, locality := range target.localities {
		if b.localityViableLocked(locality, degraded, now) {
			weights = append(weights, locality.weight)
		} else {
			weights = append(weights, 0)
		}
	}
	order := weightedOrder(weights, saltHash(keyHash, "locality"))
	filter := func(ringEndpoint RingEndpoint) bool {
		endpoint := b.endpoints[ringEndpoint.ID]
		if endpoint == nil || b.endpointEjectedLocked(endpoint, now) {
			return false
		}
		status := NormalizeHealth(endpoint.endpoint.Health)
		if degraded {
			return status == HealthDegraded
		}
		return status == HealthHealthy
	}

	for _, localityIndex := range order {
		locality := target.localities[localityIndex]
		ringEndpoint, err := locality.ring.PickWithFilter(key, filter)
		if err != nil {
			continue
		}
		endpoint := b.endpoints[ringEndpoint.ID]
		if endpoint == nil {
			continue
		}
		return PickResult{
			Endpoint:      endpoint.endpoint.Clone(),
			Priority:      b.priorities[priorityIndex].name,
			PriorityIndex: priorityIndex,
			Target:        target.name,
			Locality:      locality.name,
			Degraded:      NormalizeHealth(endpoint.endpoint.Health) == HealthDegraded,
		}, true
	}
	return PickResult{}, false
}

func (b *HierarchicalBalancer) targetViableLocked(target *targetState, degraded bool, now time.Time) bool {
	for _, locality := range target.localities {
		if b.localityViableLocked(locality, degraded, now) {
			return true
		}
	}
	return false
}

func (b *HierarchicalBalancer) localityViableLocked(locality *localityState, degraded bool, now time.Time) bool {
	for _, id := range locality.endpointIDs {
		endpoint := b.endpoints[id]
		if endpoint == nil || b.endpointEjectedLocked(endpoint, now) {
			continue
		}
		status := NormalizeHealth(endpoint.endpoint.Health)
		if degraded && status == HealthDegraded {
			return true
		}
		if !degraded && status == HealthHealthy {
			return true
		}
	}
	return false
}

// weightedOrder returns all positive-weight indices ordered by the hash's
// position in the weighted interval, wrapping after the selected index.
func weightedOrder(weights []int, hash uint64) []int {
	order := make([]int, 0, len(weights))
	total := 0
	for _, weight := range weights {
		if weight > 0 {
			total += weight
		}
	}
	if total <= 0 {
		return order
	}
	position := int(hash % uint64(total))
	start := 0
	cursor := 0
	for i, weight := range weights {
		if weight <= 0 {
			continue
		}
		cursor += weight
		if position < cursor {
			start = i
			break
		}
	}
	order = append(order, start)
	for i := start + 1; i < len(weights); i++ {
		if weights[i] > 0 {
			order = append(order, i)
		}
	}
	for i := 0; i < start; i++ {
		if weights[i] > 0 {
			order = append(order, i)
		}
	}
	return order
}

// PickEndpoint returns a copy of the selected endpoint.
func (b *HierarchicalBalancer) PickEndpoint(key string) (*Endpoint, error) {
	result, err := b.Pick(key)
	if err != nil {
		return nil, err
	}
	endpoint := result.Endpoint
	return &endpoint, nil
}

// Acquire picks an endpoint while holding one request circuit-breaker slot. The
// returned release function must be called when the RPC completes.
func (b *HierarchicalBalancer) Acquire(ctx context.Context, key string) (PickResult, func(), error) {
	if b.circuitBreaker == nil {
		result, err := b.Pick(key)
		if err != nil {
			return PickResult{}, nil, err
		}
		return result, func() {}, nil
	}
	if err := b.circuitBreaker.Acquire(ctx); err != nil {
		return PickResult{}, nil, err
	}
	result, err := b.Pick(key)
	if err != nil {
		b.circuitBreaker.Release()
		return PickResult{}, nil, err
	}
	return result, b.circuitBreaker.Release, nil
}

// SetEndpointHealth updates an endpoint's health without rebuilding any ring.
func (b *HierarchicalBalancer) SetEndpointHealth(id string, status HealthStatus) bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	endpoint := b.endpoints[id]
	if endpoint == nil {
		return false
	}
	endpoint.endpoint.Health = NormalizeHealth(status)
	return endpoint.locality.ring.UpdateHealth(id, status)
}

// SetEndpointEjected updates an endpoint's manual ejection state without
// rebuilding any ring.
func (b *HierarchicalBalancer) SetEndpointEjected(id string, ejected bool) bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	endpoint := b.endpoints[id]
	if endpoint == nil {
		return false
	}
	endpoint.endpoint.Ejected = ejected
	return endpoint.locality.ring.SetEjected(id, ejected)
}

// Endpoints returns a deterministic copy of all endpoints.
func (b *HierarchicalBalancer) Endpoints() []Endpoint {
	b.mu.RLock()
	defer b.mu.RUnlock()
	ids := make([]string, 0, len(b.endpoints))
	for id := range b.endpoints {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	endpoints := make([]Endpoint, 0, len(ids))
	for _, id := range ids {
		endpoints = append(endpoints, b.endpoints[id].endpoint.Clone())
	}
	return endpoints
}

// LocalityRing exposes a locality's ring for diagnostics.
func (b *HierarchicalBalancer) LocalityRing(priorityName, targetName, localityName string) (*RingHash, bool) {
	b.mu.RLock()
	defer b.mu.RUnlock()
	for _, priority := range b.priorities {
		if priority.name != priorityName {
			continue
		}
		for _, target := range priority.targets {
			if target.name != targetName {
				continue
			}
			for _, locality := range target.localities {
				if locality.name == localityName {
					return locality.ring, true
				}
			}
		}
	}
	return nil, false
}

// EvaluateOutliers runs the configured detector at now and returns applied
// ejections.
func (b *HierarchicalBalancer) EvaluateOutliers(now time.Time) []EjectionEvent {
	if b.outlier == nil {
		return nil
	}
	return b.outlier.Evaluate(now)
}

// RunOutliers runs periodic outlier detection until ctx is canceled.
func (b *HierarchicalBalancer) RunOutliers(ctx context.Context, callback func([]EjectionEvent)) {
	if b.outlier == nil {
		return
	}
	b.outlier.Run(ctx, callback)
}
