package xdsclient

import "time"

// Mode selects the xDS transport protocol spoken by a Manager.
type Mode int

const (
	// ModeUnspecified is the zero value; NewManager rejects it.
	ModeUnspecified Mode = iota
	// ModeSotW is the State-of-the-World protocol: every response contains
	// the full resource set and omission implies deletion.
	ModeSotW
	// ModeDelta is the incremental protocol: responses contain only changed
	// resources plus an explicit removed_resources list.
	ModeDelta
)

func (m Mode) String() string {
	switch m {
	case ModeSotW:
		return "SOTW"
	case ModeDelta:
		return "DELTA"
	default:
		return "UNSPECIFIED"
	}
}

// ResourceType identifies one of the four xDS resource families.
type ResourceType string

const (
	// LDS resource type: listeners.
	LDS ResourceType = "type.googleapis.com/envoy.config.listener.v3.Listener"
	// RDS resource type: route configurations.
	RDS ResourceType = "type.googleapis.com/envoy.config.route.v3.RouteConfiguration"
	// CDS resource type: clusters.
	CDS ResourceType = "type.googleapis.com/envoy.config.cluster.v3.Cluster"
	// EDS resource type: cluster load assignments (endpoints).
	EDS ResourceType = "type.googleapis.com/envoy.config.endpoint.v3.ClusterLoadAssignment"
)

// Wildcard is the empty resource name used to request a wildcard subscription,
// mirroring the "*"/"" wildcard semantics of the xDS protocols.
const Wildcard = ""

// LifecycleState describes where a resource currently lives in the
// warming state machine.
type LifecycleState int

const (
	// StateAbsent means the manager holds no copy of the resource.
	StateAbsent LifecycleState = iota
	// StateWarming means the resource is accepted but its dependencies are
	// not all active; an older version may still be active.
	StateWarming
	// StateActive means the resource and all of its dependencies are ready
	// and the resource is serving traffic.
	StateActive
)

func (s LifecycleState) String() string {
	switch s {
	case StateWarming:
		return "Warming"
	case StateActive:
		return "Active"
	default:
		return "Absent"
	}
}

// Endpoint is a single network endpoint belonging to an EDS resource.
type Endpoint struct {
	Address string
	Port    uint32
	Weight  uint32
}

// Resource is the protocol-neutral representation of an xDS resource.
//
// The dependency fields are interpreted per Type:
//   - LDS uses RouteConfigNames (the referenced RDS resources).
//   - RDS uses ClusterNames (the clusters the route points at).
//   - CDS uses EDSClusterName (empty means a non-EDS cluster with no
//     endpoint dependency).
//   - EDS uses Endpoints.
type Resource struct {
	Name    string
	Type    ResourceType
	Version string
	// TTL is the resource time-to-live. Zero means the resource never
	// expires. A heartbeat carrying the same version resets the timer.
	TTL time.Duration

	// LDS dependencies.
	RouteConfigNames []string
	// RDS dependencies.
	ClusterNames []string
	// CDS dependency: name of the EDS ClusterLoadAssignment.
	EDSClusterName string
	// EDS payload.
	Endpoints []Endpoint
}

// Clone returns a deep copy of the resource so callers cannot mutate manager
// state through a returned pointer.
func (r *Resource) Clone() *Resource {
	if r == nil {
		return nil
	}
	cp := *r
	if r.RouteConfigNames != nil {
		cp.RouteConfigNames = append([]string(nil), r.RouteConfigNames...)
	}
	if r.ClusterNames != nil {
		cp.ClusterNames = append([]string(nil), r.ClusterNames...)
	}
	if r.Endpoints != nil {
		cp.Endpoints = append([]Endpoint(nil), r.Endpoints...)
	}
	return &cp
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

// equalContent compares everything except Version (version equality is checked
// separately by the heartbeat path).
func (r *Resource) equalContent(other *Resource) bool {
	if r.Name != other.Name || r.Type != other.Type || r.TTL != other.TTL {
		return false
	}
	if !equalStrings(r.RouteConfigNames, other.RouteConfigNames) {
		return false
	}
	if !equalStrings(r.ClusterNames, other.ClusterNames) {
		return false
	}
	if r.EDSClusterName != other.EDSClusterName {
		return false
	}
	if len(r.Endpoints) != len(other.Endpoints) {
		return false
	}
	for i := range r.Endpoints {
		if r.Endpoints[i] != other.Endpoints[i] {
			return false
		}
	}
	return true
}

// ErrorDetail is the error_detail attached to a NACK request.
type ErrorDetail struct {
	Message string
	// Cause is the wrapped validation error (may be a BatchError).
	Cause error
}

func (e *ErrorDetail) Error() string {
	if e == nil {
		return ""
	}
	return e.Message
}

// DiscoveryRequest is the protocol-neutral discovery request that the manager
// asks the transport layer to send on the wire.
type DiscoveryRequest struct {
	TypeURL ResourceType
	Mode    Mode
	// Names is the SotW resource_names list (nil/empty for wildcard).
	Names []string
	// Wildcard reports whether this stream is a wildcard subscription.
	Wildcard bool
	// VersionInfo is the last successfully ACKed version; it stays at the
	// old value for NACKs even when the rejected response carried a newer
	// version_info.
	VersionInfo string
	// ResponseNonce is the nonce being acknowledged. It always mirrors the
	// response_nonce of the response this request answers, including NACKs.
	ResponseNonce string
	// ErrorDetail is nil for an ACK and non-nil for a NACK.
	ErrorDetail *ErrorDetail
	// InitialResourceVersions is populated only for the first request of a
	// reconnected Delta stream, mapping every held resource name to its
	// current version.
	InitialResourceVersions map[string]string
}

// IsNACK reports whether the request is a negative acknowledgement.
func (r *DiscoveryRequest) IsNACK() bool {
	return r.ErrorDetail != nil
}

// DiscoveryResponse is the protocol-neutral representation of a discovery
// response pushed by the control plane.
type DiscoveryResponse struct {
	// Mode may be left zero to inherit the manager mode.
	Mode Mode
	// TypeURL is the resource family carried by this response.
	TypeURL ResourceType
	// VersionInfo is the system version of the response (SotW always sets
	// it; Delta may leave it empty for resource-only updates).
	VersionInfo string
	// ResponseNonce must be echoed verbatim on the next request.
	ResponseNonce string
	// Resources are the SotW full set or the Delta changed resources.
	Resources []*Resource
	// RemovedResources is only meaningful for Delta; SotW ignores it
	// because omission already expresses deletion.
	RemovedResources []string
}

// Stats holds lightweight counters observable by tests and callers.
type Stats struct {
	ACKs             uint64
	NACKs            uint64
	ValidationErrors uint64
	Heartbeats       uint64
	TTLEvictions     uint64
	Promotions       uint64
}

// BatchError aggregates every validation failure found in one batch, so the
// NACK error_detail can report all of them at once.
type BatchError struct {
	Errs []error
}

func (e *BatchError) Error() string {
	if e == nil || len(e.Errs) == 0 {
		return "validation failed"
	}
	msg := "validation failed:"
	for _, err := range e.Errs {
		msg += "\n  - " + err.Error()
	}
	return msg
}

// allTypes is the fixed iteration order used during dependency recomputation.
// Leaves come first so that promotion cascades in one pass.
var allTypes = []ResourceType{EDS, RDS, CDS, LDS}
