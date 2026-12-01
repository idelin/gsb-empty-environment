package epsagg

import (
	"sort"
	"strings"
	"sync"
	"time"
)

// endpointID returns the globally unique identity of an endpoint.
func endpointID(cluster ClusterID, key string) string {
	return string(cluster) + "/" + key
}

// Engine aggregates asynchronous EndpointSlice events from multiple member
// clusters and builds topology-aware global route tables with monotonic
// watermarking, Panic Mode ejection and lease/partition protection.
//
// An Engine is safe for concurrent use of ApplyEvent, Heartbeat and the
// snapshot accessors. Time progression is explicit via Advance (or Tick when
// using the configured clock), which keeps simulations deterministic.
type Engine struct {
	mu  sync.RWMutex
	cfg Config

	clusters   map[ClusterID]*leaseInfo
	watermarks map[ClusterID]*rvWatermark
	endpoints  map[string]Endpoint

	table    *RouteTable
	revision uint64
	stats    Stats
}

// NewEngine creates an Engine with cfg. Zero-valued config fields are filled
// with safe defaults.
func NewEngine(cfg Config) *Engine {
	cfg = cfg.withDefaults()
	return &Engine{
		cfg:        cfg,
		clusters:   make(map[ClusterID]*leaseInfo),
		watermarks: make(map[ClusterID]*rvWatermark),
		endpoints:  make(map[string]Endpoint),
	}
}

// RegisterCluster registers a member cluster with a fresh Active lease stamped
// at the configured clock time. Idempotent: re-registering an existing
// cluster is a no-op and does not reset its lease or watermark.
func (e *Engine) RegisterCluster(id ClusterID) {
	e.RegisterClusterAt(id, e.cfg.Now())
}

// RegisterClusterAt registers a cluster with an explicit registration time,
// primarily for deterministic simulations.
func (e *Engine) RegisterClusterAt(id ClusterID, at time.Time) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if _, exists := e.clusters[id]; exists {
		return
	}
	e.clusters[id] = &leaseInfo{lastHeartbeat: at, status: LeaseActive}
	e.watermarks[id] = &rvWatermark{}
}

// Heartbeat renews the lease of cluster at the configured clock time.
func (e *Engine) Heartbeat(id ClusterID) error {
	return e.HeartbeatAt(id, e.cfg.Now())
}

// HeartbeatAt renews the lease of cluster at an explicit time. A heartbeat
// recovers a Stale or Expired cluster to Active immediately.
func (e *Engine) HeartbeatAt(id ClusterID, at time.Time) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	lease, ok := e.clusters[id]
	if !ok {
		e.stats.EventsUnknownCluster++
		return ErrUnknownCluster
	}
	lease.heartbeat(at)
	e.stats.Heartbeats++
	return nil
}

// ApplyEvent ingests one asynchronous EndpointSlice event.
//
// It returns accepted=false (with a nil error) when the event was discarded
// by the per-cluster resourceVersion watermark. Validation and unknown
// clusters return a non-nil error and do not advance the watermark.
func (e *Engine) ApplyEvent(ev Event) (bool, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	e.stats.EventsReceived++
	if ev.Type != EventUpsert && ev.Type != EventDelete {
		e.stats.EventsInvalid++
		return false, ErrUnknownEventType
	}
	cluster := ev.Cluster
	if _, ok := e.clusters[cluster]; !ok {
		e.stats.EventsUnknownCluster++
		return false, ErrUnknownCluster
	}

	key := ev.Key
	if key == "" {
		key = ev.Endpoint.Key
	}
	if key == "" {
		e.stats.EventsInvalid++
		return false, ErrEmptyEndpointKey
	}

	watermark := e.watermarks[cluster]
	if !watermark.accept(ev.RV) {
		e.stats.EventsDiscardedRV++
		return false, nil
	}

	id := endpointID(cluster, key)
	switch ev.Type {
	case EventUpsert:
		endpoint := ev.Endpoint
		endpoint.Key = key
		endpoint.Cluster = cluster
		e.endpoints[id] = endpoint
		e.stats.EventsAccepted++
		e.stats.UpdatesApplied++
	case EventDelete:
		delete(e.endpoints, id)
		e.stats.EventsAccepted++
		e.stats.DeletesApplied++
	}
	return true, nil
}

// Tick advances time using the configured clock and rebuilds the route table.
func (e *Engine) Tick() *RouteTable {
	return e.Advance(e.cfg.Now())
}

// Advance evaluates lease deadlines and the ejection policy at now and rebuilds
// the immutable route table. It is the deterministic simulation driver.
func (e *Engine) Advance(now time.Time) *RouteTable {
	e.mu.Lock()
	defer e.mu.Unlock()

	e.stats.Ticks++
	e.revision++
	table := e.buildTableLocked(now)
	e.table = table
	e.stats.TablesBuilt++
	return table
}

// Table returns the most recently built route table, or nil before the first
// Advance/Tick. The returned table is treated as read-only.
func (e *Engine) Table() *RouteTable {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.table
}

// StatsSnapshot returns a copy of the cumulative engine counters.
func (e *Engine) StatsSnapshot() Stats {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.stats
}

// Watermark returns the current per-cluster resourceVersion high-water mark.
func (e *Engine) Watermark(cluster ClusterID) uint64 {
	e.mu.RLock()
	defer e.mu.RUnlock()
	wm, ok := e.watermarks[cluster]
	if !ok {
		return 0
	}
	return wm.watermark()
}

func (e *Engine) buildTableLocked(now time.Time) *RouteTable {
	table := &RouteTable{
		Revision:    e.revision,
		GeneratedAt: now,
		Stats:       e.stats,
		topo:        e.cfg.topology(),
	}

	clusterIDs := make([]ClusterID, 0, len(e.clusters))
	for id := range e.clusters {
		clusterIDs = append(clusterIDs, id)
	}
	sort.Slice(clusterIDs, func(i, j int) bool { return clusterIDs[i] < clusterIDs[j] })

	endpointCount := make(map[ClusterID]int, len(e.endpoints))
	for _, endpoint := range e.endpoints {
		endpointCount[endpoint.Cluster]++
	}

	lostClusters := 0
	for _, id := range clusterIDs {
		lease := e.clusters[id]
		status := lease.advance(now, e.cfg.LeaseTimeout, e.cfg.StaleGrace)
		if status != LeaseActive {
			lostClusters++
		}
		table.Clusters = append(table.Clusters, ClusterView{
			ID:            id,
			Lease:         status,
			LastHeartbeat: lease.lastHeartbeat,
			EndpointCount: endpointCount[id],
			Lost:          status != LeaseActive,
		})
	}

	totalClusters := len(clusterIDs)
	frozen := totalClusters > 0 && 2*lostClusters > totalClusters
	table.Frozen = frozen
	if frozen {
		table.FreezeReason = "strict_majority_clusters_lost"
	}

	candidates := make([]candidate, 0, len(e.endpoints))
	for id, endpoint := range e.endpoints {
		if endpoint.Health == HealthTerminating {
			continue
		}
		leaseStatus := LeaseActive
		if lease, ok := e.clusters[endpoint.Cluster]; ok {
			leaseStatus = lease.status
		}
		candidates = append(candidates, candidate{id: id, ep: endpoint, lease: leaseStatus})
	}
	sort.Slice(candidates, func(i, j int) bool { return candidates[i].id < candidates[j].id })

	ejections := make(map[string]Ejection)
	marks := make(map[string]routeMarks)

	// Lease-driven handling: Stale endpoints are flagged and kept through the
	// grace period; Expired endpoints are ejected unless partition freeze is
	// active, in which case they are retained and marked protected.
	for _, c := range candidates {
		switch c.lease {
		case LeaseStale:
			mark := marks[c.id]
			mark.stale = true
			marks[c.id] = mark
		case LeaseExpired:
			if frozen {
				mark := marks[c.id]
				mark.stale = true
				mark.frozenProtected = true
				marks[c.id] = mark
			} else {
				ejections[c.id] = newEjection(c, EjectLeaseExpired, false, "", now)
			}
		}
	}

	survivors := make([]candidate, 0, len(candidates))
	for _, c := range candidates {
		if _, ejected := ejections[c.id]; !ejected {
			survivors = append(survivors, c)
		}
	}

	globalStatus, regionStatuses, regionMembers, globalPanic, _ :=
		evaluateScopes(survivors, e.cfg.PanicThresholdPercent)
	table.Panic = append(table.Panic, globalStatus)
	table.Panic = append(table.Panic, regionStatuses...)

	if !frozen {
		switch {
		case globalPanic:
			// A global panic switches the whole table to relaxed policy and
			// applies the global ejection cap.
			planPanicScope(survivors, "global", e.cfg.MaxEjectionPercent, now, ejections, marks)
		default:
			for _, status := range regionStatuses {
				region := strings.TrimPrefix(status.Scope, "region:")
				members := regionMembers[region]
				if status.Active {
					planPanicScope(members, status.Scope, e.cfg.MaxEjectionPercent, now, ejections, marks)
				} else {
					planNormalScope(members, now, ejections)
				}
			}
		}
	}

	for _, c := range candidates {
		if _, ejected := ejections[c.id]; ejected {
			continue
		}
		mark := marks[c.id]
		table.Routes = append(table.Routes, RouteEndpoint{
			Endpoint:        c.ep,
			Lease:           c.lease,
			Stale:           mark.stale,
			FrozenProtected: mark.frozenProtected,
			PanicRetained:   mark.panicRetained,
			PanicScope:      mark.panicScope,
		})
	}
	sort.Slice(table.Routes, func(i, j int) bool {
		a, b := table.Routes[i], table.Routes[j]
		if a.Region != b.Region {
			return a.Region < b.Region
		}
		if a.Zone != b.Zone {
			return a.Zone < b.Zone
		}
		if a.Cluster != b.Cluster {
			return a.Cluster < b.Cluster
		}
		return a.Key < b.Key
	})

	table.Ejections = make([]Ejection, 0, len(ejections))
	for _, ejection := range ejections {
		table.Ejections = append(table.Ejections, ejection)
	}
	sort.Slice(table.Ejections, func(i, j int) bool {
		a, b := table.Ejections[i], table.Ejections[j]
		if a.Cluster != b.Cluster {
			return a.Cluster < b.Cluster
		}
		if a.Key != b.Key {
			return a.Key < b.Key
		}
		return a.Reason < b.Reason
	})

	return table
}
