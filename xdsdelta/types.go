package xdsdelta

import (
	"fmt"
	"strings"
	"time"
)

// ResourceType identifies one of the four xDS resource families orchestrated
// by this package.
type ResourceType string

const (
	TypeCDS ResourceType = "CDS"
	TypeEDS ResourceType = "EDS"
	TypeLDS ResourceType = "LDS"
	TypeRDS ResourceType = "RDS"
)

// WildcardName is the special Delta xDS subscription name for a wildcard
// subscription.
const WildcardName = "*"

// allResourceTypes is ordered from leaf dependencies toward listeners so batches
// and diagnostics present the dependency chain in a stable order.
var allResourceTypes = []ResourceType{TypeEDS, TypeCDS, TypeRDS, TypeLDS}

// Valid reports whether t is one of the supported xDS resource families.
func (t ResourceType) Valid() bool {
	switch t {
	case TypeCDS, TypeEDS, TypeLDS, TypeRDS:
		return true
	default:
		return false
	}
}

// TypeURL returns the canonical v3 xDS type URL used on the wire.
func (t ResourceType) TypeURL() string {
	switch t {
	case TypeCDS:
		return "type.googleapis.com/envoy.config.cluster.v3.Cluster"
	case TypeEDS:
		return "type.googleapis.com/envoy.config.endpoint.v3.ClusterLoadAssignment"
	case TypeLDS:
		return "type.googleapis.com/envoy.config.listener.v3.Listener"
	case TypeRDS:
		return "type.googleapis.com/envoy.config.route.v3.RouteConfiguration"
	default:
		return "xds.delta/" + strings.ToLower(string(t))
	}
}

// ParseResourceType accepts the short CDS/EDS/LDS/RDS names and canonical
// xDS type URLs.
func ParseResourceType(value string) (ResourceType, bool) {
	normalized := strings.ToUpper(strings.TrimSpace(value))
	switch normalized {
	case "CDS":
		return TypeCDS, true
	case "EDS":
		return TypeEDS, true
	case "LDS":
		return TypeLDS, true
	case "RDS":
		return TypeRDS, true
	}

	switch strings.TrimSpace(value) {
	case TypeCDS.TypeURL():
		return TypeCDS, true
	case TypeEDS.TypeURL():
		return TypeEDS, true
	case TypeLDS.TypeURL():
		return TypeLDS, true
	case TypeRDS.TypeURL():
		return TypeRDS, true
	}
	return "", false
}

// Ref is the stable identity of a resource in the global configuration graph.
type Ref struct {
	Type ResourceType
	Name string
}

// String returns the human-readable / map-key form "TYPE/name".
func (r Ref) String() string {
	return string(r.Type) + "/" + r.Name
}

// Dependency is a cross-type reference from a resource to another resource.
// When Version is empty, the dependency is satisfied by the current graph
// version. When set, Reference Integrity requires that exact target version.
type Dependency struct {
	Ref
	Version string
}

// Resource is one versioned xDS configuration object. Content is opaque to
// the orchestrator and is carried verbatim in Delta responses.
type Resource struct {
	Type         ResourceType
	Name         string
	Version      string
	Content      []byte
	Dependencies []Dependency
}

// Ref returns the resource identity.
func (r Resource) Ref() Ref {
	return Ref{Type: r.Type, Name: r.Name}
}

// Clone returns a deep copy. Resource values stored in the graph are treated as
// immutable after insertion; cloning keeps callers from aliasing byte slices.
func (r Resource) Clone() Resource {
	clone := r
	if r.Content != nil {
		clone.Content = append([]byte(nil), r.Content...)
	}
	if r.Dependencies != nil {
		clone.Dependencies = append([]Dependency(nil), r.Dependencies...)
	}
	return clone
}

// ErrorDetail is the transport-independent representation of an xDS
// google.rpc.Status attached to a NACK.
type ErrorDetail struct {
	Code    int32
	Message string
}

// Error implements error.
func (e *ErrorDetail) Error() string {
	if e == nil {
		return ""
	}
	if e.Message != "" {
		return fmt.Sprintf("xDS NACK code=%d: %s", e.Code, e.Message)
	}
	return fmt.Sprintf("xDS NACK code=%d", e.Code)
}

func cloneErrorDetail(err *ErrorDetail) *ErrorDetail {
	if err == nil {
		return nil
	}
	clone := *err
	return &clone
}

// DeltaRequest mirrors the relevant fields of a DeltaDiscoveryRequest without
// requiring a protobuf dependency. Error == nil means ACK; a non-nil Error
// means NACK for Nonce.
type DeltaRequest struct {
	NodeID          string
	Type            ResourceType
	Nonce           string
	Subscribe       []string
	Unsubscribe     []string
	InitialVersions map[string]string
	Error           *ErrorDetail
}

// ChangeKind classifies a resource entry in a generated delta.
type ChangeKind string

const (
	ChangeAdded   ChangeKind = "added"
	ChangeUpdated ChangeKind = "updated"
	ChangeRemoved ChangeKind = "removed"
)

// ChangeSet is the calculated Delta set for one resource type.
type ChangeSet struct {
	Added   []string `json:"added"`
	Updated []string `json:"updated"`
	Removed []string `json:"removed_resources"`
}

// Empty reports whether the delta contains no names.
func (c ChangeSet) Empty() bool {
	return len(c.Added) == 0 && len(c.Updated) == 0 && len(c.Removed) == 0
}

// DeltaResponse is one typed DeltaDiscoveryResponse equivalent. A Batch may
// contain one response per resource type in the coordinated distribution.
type DeltaResponse struct {
	Type             ResourceType
	Nonce            string
	BatchID          uint64
	Resources        []Resource
	RemovedResources []string
	Changes          ChangeSet
}

// Batch is the atomic orchestration unit for one proxy connection. It contains
// all typed delta responses produced together after the Reference Integrity
// fence passes.
type Batch struct {
	ID           uint64
	ConnectionID string
	NodeID       string
	CreatedAt    time.Time
	Responses    []*DeltaResponse
}

// Response returns the response for t, or nil when the batch has no such type.
func (b *Batch) Response(t ResourceType) *DeltaResponse {
	if b == nil {
		return nil
	}
	for _, response := range b.Responses {
		if response.Type == t {
			return response
		}
	}
	return nil
}

// MissingDependency describes one unsatisfied edge in the integrity fence.
type MissingDependency struct {
	Dependent       Ref    `json:"dependent"`
	Dependency      Ref    `json:"dependency"`
	RequiredVersion string `json:"required_version,omitempty"`
	ActualVersion   string `json:"actual_version,omitempty"`
	Reason          string `json:"reason"`
}

// IntegrityReport is the deterministic result of traversing a subscription's
// complete cross-type dependency closure.
type IntegrityReport struct {
	Ready     bool                `json:"ready"`
	Requested []Ref               `json:"requested,omitempty"`
	Closure   []Ref               `json:"closure,omitempty"`
	Missing   []MissingDependency `json:"missing,omitempty"`
}

func (r *IntegrityReport) Error() string {
	if r == nil || r.Ready {
		return "reference integrity ready"
	}
	return fmt.Sprintf("reference integrity not ready: %d unresolved dependency edge(s)", len(r.Missing))
}

// IntegrityError is returned when a batch is withheld by the Reference
// Integrity fence.
type IntegrityError struct {
	Report IntegrityReport
}

// Error implements error.
func (e *IntegrityError) Error() string {
	if e == nil {
		return "reference integrity error"
	}
	return e.Report.Error()
}

// RequestResult reports how an inbound Delta request was processed.
type RequestResult struct {
	ConnectionID string
	NodeID       string
	Type         ResourceType
	Nonce        string
	Subscription SubscriptionView
	ACK          bool
	NACK         bool
	StaleNonce   bool
	Error        *ErrorDetail
}

// SubscriptionView is an immutable snapshot of a connection's subscription.
type SubscriptionView struct {
	Type     ResourceType
	Wildcard bool
	Explicit []string
}

// ResourceStateView is an immutable snapshot of per-resource transaction state.
type ResourceStateView struct {
	Ref            Ref
	AckedVersion   string
	SentVersion    string
	FailedVersion  string
	FailureCount   int
	LastError      *ErrorDetail
	LastSentAt     time.Time
	LastACKAt      time.Time
	LastNACKAt     time.Time
	RetryDelay     time.Duration
	RetryNotBefore time.Time
	RemovalPending bool
	RemovalFailed  bool
}

// NonceRecordView is an immutable snapshot of one nonce queue entry.
type NonceRecordView struct {
	Nonce            string
	Type             ResourceType
	BatchID          uint64
	Status           NonceStatus
	SentAt           time.Time
	ResolvedAt       time.Time
	Resources        map[string]string
	RemovedResources []string
	Error            *ErrorDetail
}

// ConnectionSnapshot is a race-safe diagnostic view of one connection.
type ConnectionSnapshot struct {
	ID            string
	NodeID        string
	Subscriptions []SubscriptionView
	Resources     []ResourceStateView
	Nonces        []NonceRecordView
	CurrentNonces map[ResourceType]string
	LastBlocked   *IntegrityReport
}

// AckedVersion returns the last confirmed version for a resource.
func (s ConnectionSnapshot) AckedVersion(t ResourceType, name string) string {
	for _, state := range s.Resources {
		if state.Ref.Type == t && state.Ref.Name == name {
			return state.AckedVersion
		}
	}
	return ""
}
