// Package quorum implements a zero-dependency replicated block-store
// controller for synchronous replication groups of 3 or 5 replicas.
//
// The protocol combines:
//
//   - a monotonic epoch (term) that fences stale leaders,
//   - a per-leader logical sequence clock, giving every block version a
//     total order (epoch, seq),
//   - quorum write arbitration (N/2+1 acknowledgements),
//   - durable promised_epoch fencing on every replica,
//   - epoch-based leader Prepare/recovery that reconciles committed and
//     pending writes before a new leader serves writes,
//   - quorum reads with automatic read-repair of lagging replicas,
//   - a deterministic, fault-injecting event transport (loss, reorder,
//     partition, latency, restart) and a register linearizability checker.
package quorum

import (
	"errors"
	"fmt"
	"hash/crc32"
)

// NodeID identifies a replica in the replication group.
type NodeID string

// BlockID identifies a logical block (volume + block offset).
type BlockID string

// Version is the total-order version of a block value. Epoch is the
// monotonic leadership epoch; Seq is the leader's logical clock value.
// Higher epoch always dominates; within an epoch higher Seq wins.
type Version struct {
	Epoch uint64
	Seq   uint64
}

// Compare returns -1 if v < other, 0 if equal, 1 if v > other.
func (v Version) Compare(other Version) int {
	if v.Epoch != other.Epoch {
		if v.Epoch < other.Epoch {
			return -1
		}
		return 1
	}
	if v.Seq != other.Seq {
		if v.Seq < other.Seq {
			return -1
		}
		return 1
	}
	return 0
}

// Less reports whether v is strictly older than other.
func (v Version) Less(other Version) bool { return v.Compare(other) < 0 }

// Greater reports whether v is strictly newer than other.
func (v Version) Greater(other Version) bool { return v.Compare(other) > 0 }

// Equal reports whether two versions are identical.
func (v Version) Equal(other Version) bool { return v.Compare(other) == 0 }

func (v Version) String() string { return fmt.Sprintf("e%d.s%d", v.Epoch, v.Seq) }

// Record is the per-logical-block state persisted on every replica:
// the version it was written with, a CRC32C checksum of the payload and
// the payload itself.
type Record struct {
	Block  BlockID `json:"block"`
	Epoch  uint64  `json:"epoch"`
	Seq    uint64  `json:"seq"`
	CRC32C uint32  `json:"crc32c"`
	Data   []byte  `json:"data"`
}

// Ver returns the (epoch, seq) version of the record.
func (r Record) Ver() Version { return Version{Epoch: r.Epoch, Seq: r.Seq} }

// CRC32C computes the Castagnoli CRC32 checksum used for record integrity.
func CRC32C(data []byte) uint32 {
	return crc32.Checksum(data, crc32.MakeTable(crc32.Castagnoli))
}

// NewRecord builds a record with a copied payload and its CRC32C checksum.
func NewRecord(block BlockID, ver Version, data []byte) Record {
	payload := append([]byte(nil), data...)
	return Record{
		Block:  block,
		Epoch:  ver.Epoch,
		Seq:    ver.Seq,
		CRC32C: CRC32C(payload),
		Data:   payload,
	}
}

// VerifyCRC reports whether the stored checksum matches the payload.
func (r Record) VerifyCRC() bool { return r.CRC32C == CRC32C(r.Data) }

// Copy returns a deep copy of the record.
func (r Record) Copy() Record {
	r.Data = append([]byte(nil), r.Data...)
	return r
}

// Sentinel protocol errors.
var (
	// ErrStaleEpoch is returned (as part of a FenceError) when a request
	// carries an epoch older than the replica's durable promised_epoch.
	ErrStaleEpoch = errors.New("quorum: request epoch is older than promised_epoch")
	// ErrNotLeader means the addressed node is not the active leader.
	ErrNotLeader = errors.New("quorum: node is not the leader")
	// ErrNotReady means the new leader has not finished Prepare recovery.
	ErrNotReady = errors.New("quorum: leader recovery is not complete")
	// ErrLeaseExpired means the leader's lease has elapsed.
	ErrLeaseExpired = errors.New("quorum: leader lease expired")
	// ErrQuorumTimeout means a quorum could not be gathered in time.
	ErrQuorumTimeout = errors.New("quorum: quorum not reached")
	// ErrCRC means a record failed CRC32C verification.
	ErrCRC = errors.New("quorum: crc32c checksum mismatch")
	// ErrNoRecord means a block has no stored value.
	ErrNoRecord = errors.New("quorum: block has no record")
	// ErrUnknownNode means a node id is not part of the group.
	ErrUnknownNode = errors.New("quorum: unknown node")
)

// FenceError is returned by a replica that rejects a request because the
// request epoch is behind its durable promised epoch. LatestEpoch carries
// the epoch the caller must adopt.
type FenceError struct {
	// Node is the rejecting replica.
	Node NodeID
	// RequestEpoch is the epoch carried by the rejected request.
	RequestEpoch uint64
	// LatestEpoch is the replica's current promised epoch.
	LatestEpoch uint64
}

func (e *FenceError) Error() string {
	return fmt.Sprintf("quorum: node %s fenced request epoch %d; latest epoch is %d",
		e.Node, e.RequestEpoch, e.LatestEpoch)
}

// IsFenceError reports whether err is a *FenceError and returns it.
func IsFenceError(err error) (*FenceError, bool) {
	var fence *FenceError
	if errors.As(err, &fence) {
		return fence, true
	}
	return nil, false
}
