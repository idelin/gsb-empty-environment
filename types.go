package bookkeeper

import (
	"fmt"
	"time"
)

// LedgerID identifies a ledger. All fragments of one logical log share it.
type LedgerID int64

// EntryID is the strictly monotonic position of an entry inside a ledger.
type EntryID int64

// BookieID identifies one Bookie process.
type BookieID string

// Config is the (E, Qw, Qa) placement policy.
//
// E  is the ensemble size: the number of Bookies that host one fragment.
// Qw is the write quorum: each entry is stored on Qw consecutive Bookies.
// Qa is the acknowledgement quorum: an entry is durably acknowledged after
// Qa distinct Bookies confirm it.
//
// The invariant E >= Qw >= Qa >= 1 is enforced by Validate.
type Config struct {
	E  int
	Qw int
	Qa int
}

// NewConfig constructs a validated quorum configuration.
func NewConfig(e, qw, qa int) (Config, error) {
	c := Config{E: e, Qw: qw, Qa: qa}
	if err := c.Validate(); err != nil {
		return Config{}, err
	}
	return c, nil
}

// Validate checks the ensemble/write/ack quorum invariant.
func (c Config) Validate() error {
	if c.E < 1 || c.Qw < 1 || c.Qa < 1 || c.E < c.Qw || c.Qw < c.Qa {
		return fmt.Errorf("%w: require E >= Qw >= Qa >= 1, got E=%d Qw=%d Qa=%d",
			ErrInvalidConfig, c.E, c.Qw, c.Qa)
	}
	return nil
}

// EnsembleSize returns E.
func (c Config) EnsembleSize() int { return c.E }

// WriteQuorumSize returns Qw.
func (c Config) WriteQuorumSize() int { return c.Qw }

// AckQuorumSize returns Qa.
func (c Config) AckQuorumSize() int { return c.Qa }

// FenceCoverage is the number of Bookies that must acknowledge a FENCE for a
// takeover to be safe: E-Qw+1. Any Qw-sized write set intersects such a set.
func (c Config) FenceCoverage() int { return c.E - c.Qw + 1 }

// AddEntryRequest is sent by a Writer (or by a recovering Reader) to one
// Bookie.
type AddEntryRequest struct {
	LedgerID    LedgerID
	EntryID     EntryID
	Data        []byte
	LAC         EntryID
	WriterToken uint64
	// Recovery is set by the fencing reader while it fills missing replicas.
	Recovery bool
}

// AddEntryResponse reports whether the Bookie persisted the entry.
type AddEntryResponse struct {
	Err error
}

// ReadEntryRequest asks one Bookie for one stored entry.
type ReadEntryRequest struct {
	LedgerID    LedgerID
	EntryID     EntryID
	WriterToken uint64
	Recovery    bool
}

// ReadEntryResponse carries a copy of the entry bytes.
type ReadEntryResponse struct {
	Data []byte
	Err  error
}

// ReadLastAddConfirmedRequest is used for both ordinary LAC discovery and the
// FENCE operation performed by a recovering reader.
type ReadLastAddConfirmedRequest struct {
	LedgerID    LedgerID
	Fence       bool
	WriterToken uint64
}

// ReadLastAddConfirmedResponse returns the Bookie's stored LAC. When Fence was
// requested, Fenced reports whether the Bookie is now fenced at (at least) the
// requester's token.
type ReadLastAddConfirmedResponse struct {
	LAC    EntryID
	Fenced bool
	Err    error
}

// CloseLedgerRequest freezes an entry id and seals the ledger on a Bookie.
type CloseLedgerRequest struct {
	LedgerID    LedgerID
	LastEntryID EntryID
	WriterToken uint64
}

// CloseLedgerResponse reports ledger closure.
type CloseLedgerResponse struct {
	Err error
}

// Bookie is the minimal storage contract used by Writer and Reader. The
// in-memory MemoryBookie is the reference implementation; the interface keeps
// the client usable with a real network transport.
type Bookie interface {
	ID() BookieID
	AddEntry(AddEntryRequest) AddEntryResponse
	ReadEntry(ReadEntryRequest) ReadEntryResponse
	ReadLastAddConfirmed(ReadLastAddConfirmedRequest) ReadLastAddConfirmedResponse
	CloseLedger(CloseLedgerRequest) CloseLedgerResponse
}

// BookieSet resolves Bookie ids and can propose healthy spare Bookies for
// ensemble changes. HealthyBookies must return a deterministic order so that
// replacement is reproducible in tests.
type BookieSet interface {
	Bookie(BookieID) (Bookie, bool)
	HealthyBookies() []BookieID
}

// WriteFuture is completed when an entry becomes part of the monotonic LAC
// prefix, not merely when it receives Qa individual acknowledgements. This is
// deliberate: completion therefore means "this write can never be rolled
// back", which is the property distributed log producers need.
type WriteFuture struct {
	EntryID EntryID

	done chan struct{}
	err  error
}

func newWriteFuture(id EntryID) *WriteFuture {
	return &WriteFuture{EntryID: id, done: make(chan struct{})}
}

func (f *WriteFuture) complete(err error) {
	select {
	case <-f.done:
		return
	default:
	}
	f.err = err
	close(f.done)
}

// Done is closed once the future has a result.
func (f *WriteFuture) Done() <-chan struct{} { return f.done }

// Completed reports whether a result is available.
func (f *WriteFuture) Completed() bool {
	select {
	case <-f.done:
		return true
	default:
		return false
	}
}

// Wait blocks until the entry is LAC-confirmed or the writer fails.
func (f *WriteFuture) Wait() error {
	<-f.done
	return f.err
}

// WaitContext is Wait with a deadline/cancellation.
func (f *WriteFuture) WaitContext(done <-chan struct{}) error {
	select {
	case <-f.done:
		return f.err
	case <-done:
		return fmt.Errorf("bookkeeper: wait cancelled for entry %d", f.EntryID)
	}
}

// WaitTimeout is Wait with a wall-clock deadline. It is intended for tests and
// interactive callers; production code should prefer WaitContext.
func (f *WriteFuture) WaitTimeout(d time.Duration) error {
	t := time.NewTimer(d)
	defer t.Stop()
	select {
	case <-f.done:
		return f.err
	case <-t.C:
		return fmt.Errorf("bookkeeper: timed out waiting for entry %d", f.EntryID)
	}
}

// Err returns the result if the future is complete, otherwise nil.
func (f *WriteFuture) Err() error {
	select {
	case <-f.done:
		return f.err
	default:
		return nil
	}
}
