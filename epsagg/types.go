// Package epsagg implements a zero-dependency EndpointSlice aggregation and
// anomaly-ejection engine for multi-cluster cloud-native control planes.
//
// Member clusters emit asynchronous EndpointSlice change events. The engine
// enforces a per-cluster monotonic resourceVersion watermark (stale,
// out-of-order events are discarded), merges the slices into a global
// topology-aware route table, and applies an anti-avalanche ejection policy
// with Panic Mode and a configurable maximum ejection percentage. Cluster
// lease expiry marks endpoints Stale and ejects them after a grace period,
// while loss of a strict majority of clusters freezes ejection to protect the
// existing routes during a suspected control-plane partition.
//
// All time-driven behaviour is injectable through Config.Now, which makes the
// package straightforward to drive with a deterministic fake clock in
// simulations and tests.
package epsagg

import "time"

// ClusterID uniquely identifies a member cluster.
type ClusterID string

// Health is the reported serving health of an endpoint.
type Health int

const (
	// HealthUnknown means the cluster did not report a usable condition.
	HealthUnknown Health = iota
	// HealthHealthy endpoints are fully serving.
	HealthHealthy
	// HealthDegraded endpoints still serve but are partially impaired.
	HealthDegraded
	// HealthUnhealthy endpoints must not receive normal traffic.
	HealthUnhealthy
	// HealthTerminating endpoints are being drained and are never routed.
	HealthTerminating
)

// String returns the stable textual name of the health state.
func (h Health) String() string {
	switch h {
	case HealthHealthy:
		return "Healthy"
	case HealthDegraded:
		return "Degraded"
	case HealthUnhealthy:
		return "Unhealthy"
	case HealthTerminating:
		return "Terminating"
	default:
		return "Unknown"
	}
}

// EventType is the kind of EndpointSlice change carried by an Event.
type EventType int

const (
	// EventUpsert creates or replaces an endpoint.
	EventUpsert EventType = iota + 1
	// EventDelete removes an endpoint.
	EventDelete
)

// String returns the stable textual name of the event type.
func (t EventType) String() string {
	switch t {
	case EventUpsert:
		return "Upsert"
	case EventDelete:
		return "Delete"
	default:
		return "Unknown"
	}
}

// Endpoint is a single routable endpoint inside a member cluster slice.
type Endpoint struct {
	// Key is the endpoint identity within its cluster (for example an IP or
	// an EndpointSlice endpoint name). It is combined with Cluster to form a
	// globally unique engine key.
	Key string
	// Cluster is the owning member cluster. It is filled from Event.Cluster
	// when an event is applied.
	Cluster ClusterID
	// Address is the routable network address.
	Address string
	// Region is the cloud region of the endpoint.
	Region string
	// Zone is the availability zone of the endpoint.
	Zone string
	// Weight is the endpoint's relative traffic weight. Zero is normalised to
	// DefaultEndpointWeight.
	Weight int
	// Health is the latest reported health.
	Health Health
}

// Event is one asynchronous EndpointSlice change from a member cluster.
//
// RV is the per-cluster resourceVersion watermark value. Events with an RV
// less than or equal to the observed high-water mark are discarded.
type Event struct {
	Cluster  ClusterID
	RV       uint64
	Type     EventType
	Endpoint Endpoint
	// Key identifies the endpoint for EventDelete. When empty,
	// Event.Endpoint.Key is used.
	Key string
}

// Locality is the traffic origin topology used for topology-aware selection.
type Locality struct {
	Region string
	Zone   string
}

// LeaseStatus is the heartbeat/lease state of a member cluster.
type LeaseStatus int

const (
	// LeaseActive means heartbeats are fresh.
	LeaseActive LeaseStatus = iota
	// LeaseStale means the lease timeout elapsed but the grace period has not
	// expired; the cluster's endpoints are flagged Stale and retained.
	LeaseStale
	// LeaseExpired means the grace period elapsed; endpoints are eligible for
	// smooth ejection unless ejection is frozen.
	LeaseExpired
)

// String returns the stable textual name of the lease status.
func (s LeaseStatus) String() string {
	switch s {
	case LeaseActive:
		return "Active"
	case LeaseStale:
		return "Stale"
	case LeaseExpired:
		return "Expired"
	default:
		return "Unknown"
	}
}

// TopologyTier is the locality hierarchy level of an endpoint relative to a
// query Locality.
type TopologyTier int

const (
	// TierSameAZ is the closest tier: same region and same availability zone.
	TierSameAZ TopologyTier = iota
	// TierSameRegion is the middle tier: same region, different zone.
	TierSameRegion
	// TierCrossRegion is the fallback tier: a different region.
	TierCrossRegion
)

// String returns the stable textual name of the topology tier.
func (t TopologyTier) String() string {
	switch t {
	case TierSameAZ:
		return "same-az"
	case TierSameRegion:
		return "same-region"
	case TierCrossRegion:
		return "cross-region"
	default:
		return "unknown"
	}
}

// EjectReason explains why an endpoint was removed from the routing table.
type EjectReason string

const (
	// EjectLeaseExpired: owning cluster lease passed timeout plus grace.
	EjectLeaseExpired EjectReason = "lease_expired"
	// EjectUnhealthy: endpoint reported unhealthy (or unknown) under policy.
	EjectUnhealthy EjectReason = "unhealthy"
	// EjectDegraded: degraded endpoint excluded in normal (non-panic) mode.
	EjectDegraded EjectReason = "degraded"
)

// PanicStatus describes Panic Mode evaluation for one scope.
type PanicStatus struct {
	// Scope is "global" or "region:<region>".
	Scope string
	// Healthy is the number of fully healthy endpoints in the scope.
	Healthy int
	// Total is the number of policy candidates in the scope.
	Total int
	// ThresholdPercent is the configured healthy-ratio trigger.
	ThresholdPercent int
	// Active reports whether Panic Mode is active for the scope.
	Active bool
}

// Ejection is a record of one endpoint removed from the route table.
type Ejection struct {
	Key     string
	Cluster ClusterID
	Region  string
	Zone    string
	Reason  EjectReason
	// Panic is true when the ejection was decided under Panic Mode policy.
	Panic bool
	// Scope is the panic scope that produced the decision ("" otherwise).
	Scope string
	At    time.Time
}

// RouteEndpoint is one endpoint present in the generated global route table.
type RouteEndpoint struct {
	Endpoint
	// Lease is the owning cluster's lease status at build time.
	Lease LeaseStatus
	// Stale marks endpoints whose cluster heartbeat timed out.
	Stale bool
	// FrozenProtected marks endpoints that would have been lease-ejected but
	// were retained because majority-loss freeze is active.
	FrozenProtected bool
	// PanicRetained marks unhealthy endpoints kept because the panic ejection
	// cap (maxEjectionPercent) was exhausted.
	PanicRetained bool
	// PanicScope records the panic scope relaxing this endpoint, if any.
	PanicScope string
}

// ClusterView is a per-cluster summary in a RouteTable.
type ClusterView struct {
	ID            ClusterID
	Lease         LeaseStatus
	LastHeartbeat time.Time
	// EndpointCount is the number of endpoints currently stored for cluster.
	EndpointCount int
	// Lost is true when the lease is not Active.
	Lost bool
}

// Stats are cumulative engine counters.
type Stats struct {
	EventsReceived       uint64
	EventsAccepted       uint64
	EventsDiscardedRV    uint64
	EventsUnknownCluster uint64
	EventsInvalid        uint64
	Heartbeats           uint64
	UpdatesApplied       uint64
	DeletesApplied       uint64
	Ticks                uint64
	TablesBuilt          uint64
}

// RouteTable is the immutable, topology-aware global routing result for one
// engine build.
type RouteTable struct {
	// Revision is the monotonically increasing table build number.
	Revision uint64
	// GeneratedAt is the simulation/engine time of the build.
	GeneratedAt time.Time
	// Frozen is true when majority-cluster-loss protection froze ejection.
	Frozen bool
	// FreezeReason explains the freeze, if Frozen.
	FreezeReason string
	// Clusters is the sorted per-cluster lease view.
	Clusters []ClusterView
	// Panic is the sorted panic evaluation for the global scope and regions.
	Panic []PanicStatus
	// Routes are the included endpoints sorted by topology and identity.
	Routes []RouteEndpoint
	// Ejections are the endpoints excluded by policy for this build.
	Ejections []Ejection
	// Stats is a copy of the cumulative engine counters at build time.
	Stats Stats

	// topo carries the resolved topology weights for Select.
	topo topologyConfig
}
