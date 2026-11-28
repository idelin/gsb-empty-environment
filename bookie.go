package bookkeeper

import (
	"bytes"
	"fmt"
	"sync"
)

// MemoryBookie is a deterministic in-memory Bookie. It is safe for concurrent
// use and models the three storage-side rules that make BookKeeper recoverable:
//
//   - entries are stored by id and may arrive out of order;
//   - LAC is advanced only by piggybacked values from a writer, never by
//     guessing from the set of stored entry ids;
//   - a FENCE installs a monotonically increasing writer token and rejects all
//     writes carrying an older token.
//
// It intentionally does not garbage-collect entries: tests and recovery need to
// inspect historical copies.
type MemoryBookie struct {
	mu      sync.Mutex
	id      BookieID
	up      bool
	ledgers map[LedgerID]*bookieLedger
}

type bookieLedger struct {
	entries     map[EntryID][]byte
	lac         EntryID
	lastEntryID EntryID
	fenced      bool
	fenceToken  uint64
	closed      bool
}

func newBookieLedger() *bookieLedger {
	return &bookieLedger{
		entries:     make(map[EntryID][]byte),
		lac:         -1,
		lastEntryID: -1,
	}
}

// NewMemoryBookie creates an available Bookie with the given id.
func NewMemoryBookie(id BookieID) *MemoryBookie {
	return &MemoryBookie{
		id:      id,
		up:      true,
		ledgers: make(map[LedgerID]*bookieLedger),
	}
}

// ID returns the Bookie identifier.
func (b *MemoryBookie) ID() BookieID { return b.id }

// SetUp models a Bookie going offline or coming back online. Offline Bookies
// fail every operation with ErrBookieDown.
func (b *MemoryBookie) SetUp(up bool) {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.up = up
}

// Up reports availability.
func (b *MemoryBookie) Up() bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.up
}

func (b *MemoryBookie) state(id LedgerID) *bookieLedger {
	st, ok := b.ledgers[id]
	if !ok {
		st = newBookieLedger()
		b.ledgers[id] = st
	}
	return st
}

// AddEntry persists one entry copy. A repeated write with identical bytes is
// idempotent (recovery relies on this); a repeated id with different bytes is
// rejected.
func (b *MemoryBookie) AddEntry(req AddEntryRequest) AddEntryResponse {
	b.mu.Lock()
	defer b.mu.Unlock()

	if !b.up {
		return AddEntryResponse{Err: fmt.Errorf("%w: %s", ErrBookieDown, b.id)}
	}
	if req.EntryID < 0 {
		return AddEntryResponse{Err: fmt.Errorf("%w: %d", ErrInvalidEntry, req.EntryID)}
	}

	st := b.state(req.LedgerID)
	if st.fenced && req.WriterToken < st.fenceToken {
		return AddEntryResponse{Err: fmt.Errorf("%w: ledger %d token %d < fence %d",
			ErrFenced, req.LedgerID, req.WriterToken, st.fenceToken)}
	}
	if st.closed {
		return AddEntryResponse{Err: fmt.Errorf("%w: ledger %d", ErrLedgerClosed, req.LedgerID)}
	}
	// A writer with a token at least as new as the fence may continue, but it
	// must never lower the fence afterwards.
	if req.WriterToken > st.fenceToken {
		st.fenceToken = req.WriterToken
	}

	existing, exists := st.entries[req.EntryID]
	if !exists && !req.Recovery && req.EntryID <= st.lac {
		// The entry is already part of the confirmed prefix. Only a recovery
		// writer, which can prove it is repairing a replica, may fill it.
		return AddEntryResponse{Err: fmt.Errorf("%w: ledger %d entry %d <= LAC %d",
			ErrEntryAlreadyConfirmed, req.LedgerID, req.EntryID, st.lac)}
	}
	if exists {
		if !bytes.Equal(existing, req.Data) {
			return AddEntryResponse{Err: fmt.Errorf("%w: ledger %d entry %d",
				ErrEntryConflict, req.LedgerID, req.EntryID)}
		}
	} else {
		st.entries[req.EntryID] = append([]byte(nil), req.Data...)
		if req.EntryID > st.lastEntryID {
			st.lastEntryID = req.EntryID
		}
	}

	// LAC is learned only from the writer's piggyback field. A bookie never
	// infers it from locally present (possibly partially written) entries.
	lac := req.LAC
	if lac > req.EntryID-1 {
		lac = req.EntryID - 1
	}
	if lac > st.lac {
		st.lac = lac
	}
	return AddEntryResponse{}
}

// ReadEntry returns a stored copy. Missing ledgers and missing entries both
// report ErrNoSuchEntry so recovery can count a "no such entry" answer.
func (b *MemoryBookie) ReadEntry(req ReadEntryRequest) ReadEntryResponse {
	b.mu.Lock()
	defer b.mu.Unlock()

	if !b.up {
		return ReadEntryResponse{Err: fmt.Errorf("%w: %s", ErrBookieDown, b.id)}
	}
	if req.EntryID < 0 {
		return ReadEntryResponse{Err: fmt.Errorf("%w: %d", ErrInvalidEntry, req.EntryID)}
	}
	st, ok := b.ledgers[req.LedgerID]
	if !ok {
		return ReadEntryResponse{Err: fmt.Errorf("%w: ledger %d entry %d",
			ErrNoSuchEntry, req.LedgerID, req.EntryID)}
	}
	if st.fenced && req.WriterToken < st.fenceToken {
		return ReadEntryResponse{Err: fmt.Errorf("%w: ledger %d token %d < fence %d",
			ErrFenced, req.LedgerID, req.WriterToken, st.fenceToken)}
	}
	data, ok := st.entries[req.EntryID]
	if !ok {
		return ReadEntryResponse{Err: fmt.Errorf("%w: ledger %d entry %d",
			ErrNoSuchEntry, req.LedgerID, req.EntryID)}
	}
	return ReadEntryResponse{Data: append([]byte(nil), data...)}
}

// ReadLastAddConfirmed optionally fences the ledger at the caller's token and
// returns the stored LAC.
func (b *MemoryBookie) ReadLastAddConfirmed(req ReadLastAddConfirmedRequest) ReadLastAddConfirmedResponse {
	b.mu.Lock()
	defer b.mu.Unlock()

	if !b.up {
		return ReadLastAddConfirmedResponse{Err: fmt.Errorf("%w: %s", ErrBookieDown, b.id)}
	}
	st := b.state(req.LedgerID)
	if st.fenced && req.WriterToken < st.fenceToken {
		return ReadLastAddConfirmedResponse{Err: fmt.Errorf("%w: ledger %d token %d < fence %d",
			ErrFenced, req.LedgerID, req.WriterToken, st.fenceToken)}
	}
	if req.Fence {
		st.fenced = true
		if req.WriterToken > st.fenceToken {
			st.fenceToken = req.WriterToken
		}
	}
	return ReadLastAddConfirmedResponse{LAC: st.lac, Fenced: st.fenced}
}

// CloseLedger seals the Bookie copy at lastEntryID. Closing is idempotent.
func (b *MemoryBookie) CloseLedger(req CloseLedgerRequest) CloseLedgerResponse {
	b.mu.Lock()
	defer b.mu.Unlock()

	if !b.up {
		return CloseLedgerResponse{Err: fmt.Errorf("%w: %s", ErrBookieDown, b.id)}
	}
	if req.LastEntryID < -1 {
		return CloseLedgerResponse{Err: fmt.Errorf("%w: %d", ErrInvalidEntry, req.LastEntryID)}
	}
	st := b.state(req.LedgerID)
	if st.fenced && req.WriterToken < st.fenceToken {
		return CloseLedgerResponse{Err: fmt.Errorf("%w: ledger %d token %d < fence %d",
			ErrFenced, req.LedgerID, req.WriterToken, st.fenceToken)}
	}
	if req.WriterToken > st.fenceToken {
		st.fenceToken = req.WriterToken
	}
	if st.closed {
		if st.lastEntryID == req.LastEntryID {
			return CloseLedgerResponse{}
		}
		return CloseLedgerResponse{Err: fmt.Errorf("%w: ledger %d already closed at %d",
			ErrLedgerClosed, req.LedgerID, st.lastEntryID)}
	}
	st.closed = true
	st.lastEntryID = req.LastEntryID
	if req.LastEntryID > st.lac {
		st.lac = req.LastEntryID
	}
	return CloseLedgerResponse{}
}

// LedgerLAC returns the stored piggybacked LAC for a ledger.
func (b *MemoryBookie) LedgerLAC(id LedgerID) (EntryID, bool) {
	b.mu.Lock()
	defer b.mu.Unlock()
	st, ok := b.ledgers[id]
	if !ok {
		return -1, false
	}
	return st.lac, true
}

// Entry returns a copy of one stored entry.
func (b *MemoryBookie) Entry(id LedgerID, entryID EntryID) ([]byte, bool) {
	b.mu.Lock()
	defer b.mu.Unlock()
	st, ok := b.ledgers[id]
	if !ok {
		return nil, false
	}
	data, ok := st.entries[entryID]
	if !ok {
		return nil, false
	}
	return append([]byte(nil), data...), true
}

// HasEntry reports whether an entry copy is stored.
func (b *MemoryBookie) HasEntry(id LedgerID, entryID EntryID) bool {
	_, ok := b.Entry(id, entryID)
	return ok
}

// EntryIDs returns the sorted set of stored entry ids for a ledger.
func (b *MemoryBookie) EntryIDs(id LedgerID) []EntryID {
	b.mu.Lock()
	defer b.mu.Unlock()
	st, ok := b.ledgers[id]
	if !ok {
		return nil
	}
	ids := make([]EntryID, 0, len(st.entries))
	for eid := range st.entries {
		ids = append(ids, eid)
	}
	// The number of entries per bookie is small in tests; insertion sort keeps
	// the helper allocation-light and deterministic.
	for i := 1; i < len(ids); i++ {
		for j := i; j > 0 && ids[j] < ids[j-1]; j-- {
			ids[j], ids[j-1] = ids[j-1], ids[j]
		}
	}
	return ids
}

// IsFenced reports the fencing state of a ledger copy.
func (b *MemoryBookie) IsFenced(id LedgerID) bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	st, ok := b.ledgers[id]
	return ok && st.fenced
}

// FenceToken returns the highest fencing token seen for a ledger.
func (b *MemoryBookie) FenceToken(id LedgerID) uint64 {
	b.mu.Lock()
	defer b.mu.Unlock()
	st, ok := b.ledgers[id]
	if !ok {
		return 0
	}
	return st.fenceToken
}

// IsClosed reports whether a ledger copy is sealed.
func (b *MemoryBookie) IsClosed(id LedgerID) bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	st, ok := b.ledgers[id]
	return ok && st.closed
}

// StoredLastEntryID returns the highest entry id physically present.
func (b *MemoryBookie) StoredLastEntryID(id LedgerID) EntryID {
	b.mu.Lock()
	defer b.mu.Unlock()
	st, ok := b.ledgers[id]
	if !ok {
		return -1
	}
	return st.lastEntryID
}
