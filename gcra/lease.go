package gcra

import (
	"context"
	"time"
)

// NodeID identifies an edge node.
type NodeID string

// LeaseID identifies a batch lease.
type LeaseID string

// LeaseState is the lifecycle state of a batch lease.
type LeaseState int

const (
	LeaseActive LeaseState = iota
	LeaseReturned
	LeaseExpired
)

func (s LeaseState) String() string {
	switch s {
	case LeaseActive:
		return "active"
	case LeaseReturned:
		return "returned"
	case LeaseExpired:
		return "expired"
	default:
		return "unknown"
	}
}

// Lease is a batch of pre-fetched quota granted to one edge node for one key.
type Lease struct {
	ID                      LeaseID       `json:"id"`
	NodeID                  NodeID        `json:"node_id"`
	Key                     string        `json:"key"`
	Shard                   int           `json:"shard"`
	Granted                 int64         `json:"granted"`
	Consumed                int64         `json:"consumed"`
	IssuedAt                time.Time     `json:"issued_at"`
	ExpiresAt               time.Time     `json:"expires_at"`
	ReturnedAt              time.Time     `json:"returned_at,omitempty"`
	ConfigVersion           uint64        `json:"config_version"`
	EmissionInterval        time.Duration `json:"emission_interval"`
	DelayVariationTolerance time.Duration `json:"delay_variation_tolerance"`
	State                   LeaseState    `json:"state"`
}

// Remaining returns the coordinator-known unconsumed amount. For an active
// lease the authoritative node-local remaining is maintained by the Node.
func (l Lease) Remaining() int64 {
	if l.Consumed >= l.Granted {
		return 0
	}
	return l.Granted - l.Consumed
}

// FetchRequest asks the coordinator for one batch lease. ReplaceLeaseID can
// atomically settle the node's previous lease; ReplaceConsumed is the number
// of tokens actually used from that lease.
type FetchRequest struct {
	NodeID          NodeID
	Key             string
	Wanted          int64
	Now             time.Time
	TTL             time.Duration
	ReplaceLeaseID  LeaseID
	ReplaceConsumed int64
}

// ReturnRequest settles and returns an active lease.
type ReturnRequest struct {
	Key      string
	LeaseID  LeaseID
	Consumed int64
	Now      time.Time
}

// ReturnReceipt reports the amount released back to GCRA.
type ReturnReceipt struct {
	LeaseID        LeaseID
	Consumed       int64
	ReleasedTokens int64
	State          LeaseState
}

// LeaseFetcher is the edge-to-center protocol. The in-process Coordinator
// implements it; production deployments can implement it over HTTP/gRPC.
type LeaseFetcher interface {
	FetchLease(ctx context.Context, request FetchRequest) (Lease, error)
	ReturnLease(ctx context.Context, request ReturnRequest) (ReturnReceipt, error)
}
