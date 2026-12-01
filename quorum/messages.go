package quorum

import "fmt"

// Kind identifies an RPC message kind.
type Kind string

const (
	// KindPrepare is sent by a candidate new leader to gather state and
	// promise a new epoch.
	KindPrepare Kind = "prepare"
	// KindPrepareAck is a replica's Prepare response carrying its state.
	KindPrepareAck Kind = "prepare-ack"
	// KindAppend replicates a block record (write or recovery repair).
	KindAppend Kind = "append"
	// KindAppendAck acknowledges an Append.
	KindAppendAck Kind = "append-ack"
	// KindRead fans a quorum read out to replicas.
	KindRead Kind = "read"
	// KindReadAck returns a replica's local record for a block.
	KindReadAck Kind = "read-ack"
)

// Request is a point-to-point RPC request. Every request carries the
// sender's current Epoch so replicas can apply the epoch fence before
// touching state.
type Request struct {
	// ID correlates request and response. Assigned by the originating Node.
	ID uint64
	// Kind is the RPC kind.
	Kind Kind
	// From is the sender node.
	From NodeID
	// To is the target replica.
	To NodeID
	// Epoch is the sender's leadership/promised epoch (fence token).
	Epoch uint64

	// Block is the target logical block for Read.
	Block BlockID
	// Record is the payload for Append (write or recovery).
	Record *Record
}

// Response is the reply to a Request.
type Response struct {
	// ID echoes Request.ID.
	ID uint64
	// Kind echoes the request kind.
	Kind Kind
	// From is the responding replica.
	From NodeID
	// To is the original sender.
	To NodeID

	// OK is true when the request was applied/answered successfully.
	OK bool
	// Err carries a non-fatal failure description when OK is false and
	// RejectedByEpoch is false.
	Err string

	// RejectedByEpoch is true when the fence gate rejected the request.
	RejectedByEpoch bool
	// LatestEpoch is the rejecting replica's promised_epoch.
	LatestEpoch uint64

	// PromiseEpoch is the responder's durable promised epoch.
	PromiseEpoch uint64
	// LeaseUntil is the simulated logical time until which the responder
	// grants a lease for the requested epoch.
	LeaseUntil int64

	// Records carries the responder's full block set for PrepareAck.
	Records []Record
	// Record carries the responder's current block record for AppendAck/ReadAck.
	Record *Record
}

func (r *Request) String() string {
	if r == nil {
		return "<nil request>"
	}
	switch r.Kind {
	case KindAppend:
		if r.Record != nil {
			return fmt.Sprintf("req#%d %s %s->%s epoch=%d block=%s ver=%s",
				r.ID, r.Kind, r.From, r.To, r.Epoch, r.Record.Block, r.Record.Ver())
		}
	case KindRead:
		return fmt.Sprintf("req#%d %s %s->%s epoch=%d block=%s",
			r.ID, r.Kind, r.From, r.To, r.Epoch, r.Block)
	case KindPrepare:
		return fmt.Sprintf("req#%d %s %s->%s epoch=%d", r.ID, r.Kind, r.From, r.To, r.Epoch)
	}
	return fmt.Sprintf("req#%d %s %s->%s", r.ID, r.Kind, r.From, r.To)
}

func (s *Response) String() string {
	if s == nil {
		return "<nil response>"
	}
	if s.RejectedByEpoch {
		return fmt.Sprintf("resp#%d %s from=%s fence latest=%d", s.ID, s.Kind, s.From, s.LatestEpoch)
	}
	if !s.OK {
		return fmt.Sprintf("resp#%d %s from=%s err=%s", s.ID, s.Kind, s.From, s.Err)
	}
	return fmt.Sprintf("resp#%d %s from=%s ok", s.ID, s.Kind, s.From)
}

// Config tunes the deterministic simulation. Time values are abstract
// logical ticks; the simulator's clock is advanced by event delivery.
type Config struct {
	// N is the replica count (3 or 5 in the supported configurations).
	N int
	// Quorum is the acknowledgement threshold (defaults to N/2+1).
	Quorum int
	// LeaseTTL is how many ticks a Prepare lease grant lasts.
	LeaseTTL int64
	// RPCTimeout is the tick interval after which an unanswered RPC is
	// retransmitted.
	RPCTimeout int64
	// MaxRPCRetry caps retransmissions; 0 means unlimited (deterministic
	// liveness under eventual delivery).
	MaxRPCRetry int
}

// DefaultConfig returns the standard config for n replicas.
func DefaultConfig(n int) Config {
	return Config{
		N:           n,
		Quorum:      n/2 + 1,
		LeaseTTL:    10_000,
		RPCTimeout:  25,
		MaxRPCRetry: 0,
	}
}

// withDefaults fills zero fields and validates the configuration.
func (c Config) withDefaults() (Config, error) {
	if c.N == 0 {
		c.N = 3
	}
	if c.N < 3 {
		return c, fmt.Errorf("quorum: replication group size must be >= 3, got %d", c.N)
	}
	if c.Quorum == 0 {
		c.Quorum = c.N/2 + 1
	}
	if c.Quorum < c.N/2+1 || c.Quorum > c.N {
		return c, fmt.Errorf("quorum: invalid quorum %d for N=%d", c.Quorum, c.N)
	}
	if c.LeaseTTL <= 0 {
		c.LeaseTTL = 10_000
	}
	if c.RPCTimeout <= 0 {
		c.RPCTimeout = 25
	}
	return c, nil
}
