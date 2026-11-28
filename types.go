// Package xdsbalancer implements the data-plane pieces of a gRPC xDS
// hierarchical load balancer: priority failover, weighted target and locality
// selection, deterministic ring-hash routing, outlier detection, and request
// circuit breaking.
//
// The package intentionally depends only on the Go standard library.
package xdsbalancer

import "errors"

const (
	// DefaultOverprovisioningFactor is the xDS default priority overprovisioning
	// factor. A priority can absorb this much more traffic than its healthy
	// endpoint ratio would otherwise permit.
	DefaultOverprovisioningFactor = 1.4

	// DefaultOverloadFactor is an alias for DefaultOverprovisioningFactor.
	DefaultOverloadFactor = DefaultOverprovisioningFactor

	// DefaultMinRingSize and DefaultMaxRingSize match the usual xDS ring-hash
	// bounds and keep small clusters well distributed.
	DefaultMinRingSize = 1024
	DefaultMaxRingSize = 8 * 1024 * 1024
)

var (
	// ErrNoHealthyEndpoint is returned when a picker cannot find any endpoint
	// that is both present in a ring and currently serving.
	ErrNoHealthyEndpoint = errors.New("xdsbalancer: no healthy endpoint")

	// ErrNoEndpoint is returned when a configuration contains no routable
	// endpoint at all.
	ErrNoEndpoint = errors.New("xdsbalancer: no endpoint")

	// ErrInvalidConfiguration identifies a structurally invalid configuration.
	ErrInvalidConfiguration = errors.New("xdsbalancer: invalid configuration")

	// ErrTooManyPendingRequests is returned by a request circuit breaker when
	// its pending-request queue is full.
	ErrTooManyPendingRequests = errors.New("xdsbalancer: too many pending requests")

	// ErrCircuitOpen is a convenience error for callers that use TryAcquire.
	ErrCircuitOpen = errors.New("xdsbalancer: circuit breaker is open")
)

// HealthStatus mirrors the endpoint health values used by xDS.
type HealthStatus string

const (
	// HealthHealthy is the only status that may receive normal traffic.
	HealthHealthy HealthStatus = "HEALTHY"
	// HealthDegraded is a serving status used only for priority failover.
	HealthDegraded HealthStatus = "DEGRADED"
	// HealthTransientFailure must never receive new traffic.
	HealthTransientFailure HealthStatus = "TRANSIENT_FAILURE"
	// HealthDraining is treated as unavailable for new traffic.
	HealthDraining HealthStatus = "DRAINING"

	// Short aliases for callers that do not need the Health prefix.
	Healthy          = HealthHealthy
	Degraded         = HealthDegraded
	TransientFailure = HealthTransientFailure
	Draining         = HealthDraining
)

// NormalizeHealth treats an empty status as HEALTHY. This makes the zero value
// of Endpoint and RingEndpoint useful.
func NormalizeHealth(status HealthStatus) HealthStatus {
	if status == "" {
		return HealthHealthy
	}
	return status
}

// IsServing reports whether the status may receive traffic at all. Degraded
// endpoints may only receive failover traffic; callers decide that policy.
func (s HealthStatus) IsServing() bool {
	switch NormalizeHealth(s) {
	case HealthHealthy, HealthDegraded:
		return true
	default:
		return false
	}
}

// IsHealthy reports whether the endpoint is in the strict HEALTHY state.
func (s HealthStatus) IsHealthy() bool {
	return NormalizeHealth(s) == HealthHealthy
}

// Endpoint is a leaf address in the hierarchy. ID must be stable across
// configuration updates because it is used by outlier-detection state and ring
// hash virtual nodes.
type Endpoint struct {
	ID       string
	Address  string
	Weight   int
	Health   HealthStatus
	Ejected  bool
	Metadata map[string]string
}

// Clone returns a shallow copy with an independent metadata map.
func (e Endpoint) Clone() Endpoint {
	copy := e
	if e.Metadata != nil {
		copy.Metadata = make(map[string]string, len(e.Metadata))
		for k, v := range e.Metadata {
			copy.Metadata[k] = v
		}
	}
	return copy
}

func (e Endpoint) effectiveID() string {
	if e.ID != "" {
		return e.ID
	}
	return e.Address
}

func (e Endpoint) effectiveWeight() int {
	if e.Weight <= 0 {
		return 1
	}
	return e.Weight
}
