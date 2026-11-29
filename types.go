// Package reorderbuffer implements a PostgreSQL-style logical decoding
// reorder buffer.  It receives interleaved WAL changes, reconstructs
// transaction trees (including late-assigned subtransactions), and emits
// committed transaction changes strictly ordered by commit LSN.
package reorderbuffer

import (
	"errors"
	"fmt"
)

// XID identifies a PostgreSQL transaction (including subtransactions).
type XID uint32

func (x XID) String() string { return fmt.Sprintf("%d", uint32(x)) }

// LSN is a PostgreSQL log sequence number.
type LSN uint64

// String renders an LSN in PostgreSQL's %X/%X format.
func (l LSN) String() string {
	return fmt.Sprintf("%X/%X", uint64(l)>>32, uint32(l))
}

// ChangeKind is the row operation carried by a Change.
type ChangeKind uint8

const (
	// Insert represents an INSERT.
	Insert ChangeKind = iota + 1
	// Update represents an UPDATE.
	Update
	// Delete represents a DELETE.
	Delete
)

func (k ChangeKind) String() string {
	switch k {
	case Insert:
		return "INSERT"
	case Update:
		return "UPDATE"
	case Delete:
		return "DELETE"
	default:
		return fmt.Sprintf("ChangeKind(%d)", uint8(k))
	}
}

// Change is a single logical change record read from WAL.  OldTuple is used
// by DELETE and by UPDATE when the replica identity contains the old row;
// NewTuple is used by INSERT and UPDATE.
//
// The payload slices are copied by Buffer.Change, so callers may reuse them
// immediately after the call returns.
type Change struct {
	XID        XID
	LSN        LSN
	Kind       ChangeKind
	RelationID uint32
	OldTuple   []byte
	NewTuple   []byte
}

// changeOverhead accounts for the bookkeeping and slice headers that a
// buffered change occupies in addition to its tuple payload.  It is included
// in Change.Size and therefore in the logical_decoding_work_mem accounting.
const changeOverhead int64 = 64

// Size reports the number of bytes charged against logical_decoding_work_mem
// for this change.
func (c Change) Size() int64 {
	return changeOverhead + int64(len(c.OldTuple)) + int64(len(c.NewTuple))
}

func (c Change) validate() error {
	switch c.Kind {
	case Insert, Update, Delete:
		return nil
	default:
		return fmt.Errorf("%w: %s", ErrInvalidChange, c.Kind)
	}
}

func (c Change) clone() Change {
	c.OldTuple = cloneBytes(c.OldTuple)
	c.NewTuple = cloneBytes(c.NewTuple)
	return c
}

func cloneBytes(b []byte) []byte {
	if len(b) == 0 {
		return nil
	}
	out := make([]byte, len(b))
	copy(out, b)
	return out
}

// Committed is a committed top-level transaction.  Its changes are produced
// lazily by Next so that a committed transaction that was partially spilled
// can be merged from memory and spill blocks without materialising the whole
// transaction at once.
type Committed struct {
	XID         XID
	CommitLSN   LSN
	FirstLSN    LSN
	ChangeCount int

	buf        *Buffer
	iter       *mergeIterator
	memSources [][]record
	segments   []spillSegment
	order      uint64
	emitted    int
	closed     bool
}

// Next returns the next change in the transaction.  The bool is false once the
// transaction is exhausted.  Exhausting the iterator confirms the commit to the
// buffer (i.e. advances ConfirmedFlushLSN and RestartLSN appropriately).
func (c *Committed) Next() (Change, bool, error) {
	if c.closed {
		return Change{}, false, nil
	}
	if c.iter == nil {
		if err := c.finish(true); err != nil {
			return Change{}, false, err
		}
		return Change{}, false, nil
	}
	rec, ok, err := c.iter.Next()
	if err != nil {
		_ = c.Close()
		return Change{}, false, err
	}
	if !ok {
		if err := c.finish(true); err != nil {
			return Change{}, false, err
		}
		return Change{}, false, nil
	}
	c.emitted++
	if c.ChangeCount > 0 && c.emitted >= c.ChangeCount {
		if err := c.finish(true); err != nil {
			return rec.change, true, err
		}
	}
	return rec.change, true, nil
}

// Changes consumes the entire transaction and returns its changes in strict
// LSN order.  It closes the iterator on success.  Use Next when the caller
// wants streaming delivery instead.
func (c *Committed) Changes() ([]Change, error) {
	changes := make([]Change, 0, c.ChangeCount)
	for {
		ch, ok, err := c.Next()
		if err != nil {
			_ = c.Close()
			return changes, err
		}
		if !ok {
			return changes, nil
		}
		changes = append(changes, ch)
	}
}

// Close releases spill blocks and readers.  If the transaction was fully
// consumed, Close is a no-op.  Closing a partially consumed transaction does
// not advance ConfirmedFlushLSN; such a transaction must be decoded again
// after a crash.
func (c *Committed) Close() error {
	if c.closed {
		return nil
	}
	return c.finish(false)
}

func (c *Committed) finish(complete bool) error {
	if c.closed {
		return nil
	}
	c.closed = true

	var firstErr error
	if c.iter != nil {
		if err := c.iter.Close(); err != nil {
			firstErr = err
		}
	}
	if c.buf != nil {
		if err := c.buf.releaseOutput(c, complete); err != nil && firstErr == nil {
			firstErr = err
		}
	}
	return firstErr
}

// Stats is a point-in-time view of buffer memory and spill usage.
type Stats struct {
	ActiveTxns         int
	ActiveMemBytes     int64
	PeakActiveMemBytes int64
	SpilledBytes       int64
	SpillBlocks        int
	ReadyTxns          int
	OpenOutputs        int
	RestartLSN         LSN
	ConfirmedFlushLSN  LSN
}

// Config configures a Buffer.
type Config struct {
	// WorkMem is the logical_decoding_work_mem limit in bytes.  A positive
	// value is a hard cap on in-memory, uncommitted change bytes.  Zero means
	// unlimited; negative values are rejected.
	WorkMem int64

	// Store receives spill blocks.  When nil, New creates a private file
	// store under os.TempDir() (and therefore honours TMPDIR).
	Store SpillStore

	// StartLSN is the initial slot restart position.  It is normally the LSN
	// supplied when the slot was created.
	StartLSN LSN

	// ConfirmedFlushLSN seeds the downstream acknowledgement watermark.
	// Committed transactions at or below this LSN are not emitted.
	ConfirmedFlushLSN LSN
}

var (
	// ErrClosed is returned when a closed Buffer is used.
	ErrClosed = errors.New("reorderbuffer: buffer is closed")
	// ErrInvalidChange is returned for an unknown change kind.
	ErrInvalidChange = errors.New("reorderbuffer: invalid change")
	// ErrInvalidConfig is returned for an invalid Config.
	ErrInvalidConfig = errors.New("reorderbuffer: invalid config")
	// ErrCycle is returned when an Assign would create a subtransaction
	// cycle.
	ErrCycle = errors.New("reorderbuffer: subtransaction cycle")
	// ErrWatermarkRegression is returned when an attempt is made to move
	// ConfirmedFlushLSN backwards.
	ErrWatermarkRegression = errors.New("reorderbuffer: confirmed flush LSN regression")
	// ErrSpillCorrupt is returned when a spill block cannot be decoded.
	ErrSpillCorrupt = errors.New("reorderbuffer: corrupt spill block")
	// ErrSpillBlockNotFound is returned by a SpillStore for an unknown block.
	ErrSpillBlockNotFound = errors.New("reorderbuffer: spill block not found")
)
