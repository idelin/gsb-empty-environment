package bookkeeper

import (
	"errors"
	"fmt"
	"sync"
)

var (
	// ErrLedgerFenced is the fatal writer error raised when the ledger
	// was fenced or its metadata modified by another actor (typically
	// a recovery process). A fenced writer can never commit again.
	ErrLedgerFenced = errors.New("bookkeeper: ledger fenced by another writer or recovery")
	// ErrWriterClosed is returned when appending to a closed writer.
	ErrWriterClosed = errors.New("bookkeeper: writer is closed")
	// ErrNoSpareBookie is the fatal writer error raised when an
	// ensemble change cannot allocate a replacement bookie.
	ErrNoSpareBookie = errors.New("bookkeeper: no spare bookie available for ensemble change")
)

// AddResult is the outcome of a single asynchronous append.
type AddResult struct {
	EntryID int64
	Err     error
}

// Writer is the single-writer ledger handle. It pipelines appends,
// advances LAC strictly in entry order, piggybacks LAC on every write,
// and performs metadata-CAS-guarded ensemble changes on bookie
// failure. It is goroutine-safe.
type Writer struct {
	store MetadataStore
	pool  *BookiePool
	id    LedgerID

	writeQuorum int
	ackQuorum   int

	mu            sync.Mutex
	cond          *sync.Cond
	meta          *LedgerMetadata
	nextEntryID   int64
	lac           int64
	pending       map[int64]*pendingEntry
	failedBookies map[BookieID]bool
	fatal         error
	closed        bool
	closeDone     bool
}

type pendingEntry struct {
	data  []byte
	acks  map[BookieID]bool
	acked bool
	done  chan AddResult
}

// NewWriter creates a ledger with the given ensemble and quorum
// parameters (E = len(ensemble), E >= writeQuorum >= ackQuorum) and
// opens it for appending.
func NewWriter(store MetadataStore, pool *BookiePool, ensemble []BookieID, writeQuorum, ackQuorum int) (*Writer, error) {
	e := len(ensemble)
	if e == 0 || writeQuorum <= 0 || ackQuorum <= 0 || writeQuorum > e || ackQuorum > writeQuorum {
		return nil, fmt.Errorf("bookkeeper: invalid quorum parameters E=%d Qw=%d Qa=%d", e, writeQuorum, ackQuorum)
	}
	seen := make(map[BookieID]bool)
	for _, id := range ensemble {
		if seen[id] {
			return nil, fmt.Errorf("bookkeeper: duplicate bookie %q in ensemble", id)
		}
		seen[id] = true
		if _, ok := pool.Get(id); !ok {
			return nil, fmt.Errorf("bookkeeper: ensemble bookie %q not in pool", id)
		}
	}
	meta, err := store.Create(&LedgerMetadata{
		EnsembleSize: e,
		WriteQuorum:  writeQuorum,
		AckQuorum:    ackQuorum,
		State:        StateOpen,
		LastEntryID:  -1,
		Fragments:    []Fragment{{FirstEntryID: 0, Ensemble: append([]BookieID(nil), ensemble...)}},
	})
	if err != nil {
		return nil, err
	}
	w := &Writer{
		store:         store,
		pool:          pool,
		id:            meta.LedgerID,
		writeQuorum:   writeQuorum,
		ackQuorum:     ackQuorum,
		meta:          meta,
		lac:           -1,
		pending:       make(map[int64]*pendingEntry),
		failedBookies: make(map[BookieID]bool),
	}
	w.cond = sync.NewCond(&w.mu)
	return w, nil
}

// ID returns the ledger ID.
func (w *Writer) ID() LedgerID { return w.id }

// LAC returns the writer's current Last Add Confirmed.
func (w *Writer) LAC() int64 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.lac
}

// Err returns the fatal error that terminated the writer, if any.
func (w *Writer) Err() error {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.fatal
}

// Add appends data and blocks until the entry is confirmed (its ack
// quorum landed and all previous entries were confirmed).
func (w *Writer) Add(data []byte) (int64, error) {
	r := <-w.AddAsync(data)
	return r.EntryID, r.Err
}

// AddAsync appends data and returns a channel (buffered, size 1) that
// receives the result once the entry is confirmed or the write fails.
func (w *Writer) AddAsync(data []byte) <-chan AddResult {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.fatal != nil {
		ch := make(chan AddResult, 1)
		ch <- AddResult{EntryID: -1, Err: w.fatal}
		return ch
	}
	if w.closed {
		ch := make(chan AddResult, 1)
		ch <- AddResult{EntryID: -1, Err: ErrWriterClosed}
		return ch
	}
	eid := w.nextEntryID
	w.nextEntryID++
	pe := &pendingEntry{
		data: append([]byte(nil), data...),
		acks: make(map[BookieID]bool),
		done: make(chan AddResult, 1),
	}
	w.pending[eid] = pe
	w.sendLocked(eid, pe)
	return pe.done
}

// sendLocked issues the write of eid to its current write quorum,
// piggybacking the current LAC. Callers hold w.mu.
func (w *Writer) sendLocked(eid int64, pe *pendingEntry) {
	frag := w.meta.Fragments[len(w.meta.Fragments)-1]
	quorum := writeSet(frag.Ensemble, w.writeQuorum, eid)
	lac := w.lac
	for _, bid := range quorum {
		b, ok := w.pool.Get(bid)
		if !ok {
			continue
		}
		go func(b Bookie, bid BookieID) {
			err := b.AddEntry(w.id, eid, lac, pe.data)
			w.mu.Lock()
			w.onAck(eid, bid, err)
			w.mu.Unlock()
		}(b, bid)
	}
}

// onAck processes one bookie response. Callers hold w.mu.
func (w *Writer) onAck(eid int64, bid BookieID, err error) {
	if w.fatal != nil {
		return
	}
	pe, ok := w.pending[eid]
	if !ok {
		return // already confirmed and retired
	}
	// Ignore stale responses from bookies that are no longer in this
	// entry's write quorum (e.g. sent before an ensemble change).
	frag := w.meta.Fragments[len(w.meta.Fragments)-1]
	if !containsBookie(writeSet(frag.Ensemble, w.writeQuorum, eid), bid) {
		return
	}
	if err != nil {
		if errors.Is(err, ErrBookieFenced) {
			w.failLocked(fmt.Errorf("%w: bookie %s rejected the write", ErrLedgerFenced, bid))
			return
		}
		w.failedBookies[bid] = true
		w.ensembleChangeLocked()
		return
	}
	pe.acks[bid] = true
	if len(pe.acks) >= w.ackQuorum {
		pe.acked = true
	}
	w.advanceLACLocked()
}

// advanceLACLocked moves LAC over the contiguous confirmed prefix and
// completes the corresponding futures in order. Callers hold w.mu.
func (w *Writer) advanceLACLocked() {
	for {
		pe, ok := w.pending[w.lac+1]
		if !ok || !pe.acked {
			break
		}
		w.lac++
		delete(w.pending, w.lac)
		pe.done <- AddResult{EntryID: w.lac}
	}
	w.cond.Broadcast()
}

// ensembleChangeLocked cuts a new fragment starting at the first
// unconfirmed entry (LAC+1), replacing every failed bookie of the
// current ensemble with a spare, then rewrites all unconfirmed entries
// to the new ensemble. The metadata update is a versioned CAS: if the
// metadata was fenced or modified by another actor, the writer aborts
// immediately. Callers hold w.mu.
func (w *Writer) ensembleChangeLocked() {
	firstUnconfirmed := w.lac + 1
	cur := w.meta.Fragments[len(w.meta.Fragments)-1]

	exclude := make(map[BookieID]bool)
	for _, bid := range cur.Ensemble {
		exclude[bid] = true
	}
	for bid := range w.failedBookies {
		exclude[bid] = true
	}
	newEnsemble := append([]BookieID(nil), cur.Ensemble...)
	for i, bid := range newEnsemble {
		if !w.failedBookies[bid] {
			continue
		}
		spares := w.pool.Spares(exclude, 1)
		if len(spares) == 0 {
			w.failLocked(fmt.Errorf("%w: cannot replace bookie %s", ErrNoSpareBookie, bid))
			return
		}
		newEnsemble[i] = spares[0]
		exclude[spares[0]] = true
	}

	frag := Fragment{FirstEntryID: firstUnconfirmed, Ensemble: newEnsemble}
	meta, err := w.store.CompareAndSwap(w.id, w.meta.Version, func(m *LedgerMetadata) error {
		m.Fragments = append(m.Fragments, frag)
		return nil
	})
	if err != nil {
		// The metadata was fenced or modified underneath us: this
		// writer must never commit again.
		w.failLocked(fmt.Errorf("%w: ensemble change lost metadata CAS", ErrLedgerFenced))
		return
	}
	w.meta = meta

	// Rewrite every unconfirmed entry to the new ensemble.
	for eid, pe := range w.pending {
		pe.acks = make(map[BookieID]bool)
		pe.acked = false
		w.sendLocked(eid, pe)
	}
}

// failLocked terminally fails the writer and all pending appends.
func (w *Writer) failLocked(err error) {
	if w.fatal != nil {
		return
	}
	w.fatal = err
	for eid, pe := range w.pending {
		pe.done <- AddResult{EntryID: eid, Err: err}
		delete(w.pending, eid)
	}
	w.cond.Broadcast()
}

// Close drains all pending appends and atomically closes the ledger at
// the final LAC. If the metadata was fenced or modified concurrently,
// Close reports the takeover instead of completing.
func (w *Writer) Close() error {
	w.mu.Lock()
	w.closed = true
	for w.fatal == nil && len(w.pending) > 0 {
		w.cond.Wait()
	}
	if w.fatal != nil {
		err := w.fatal
		w.mu.Unlock()
		return err
	}
	if w.closeDone {
		w.mu.Unlock()
		return nil
	}
	last, version := w.lac, w.meta.Version
	w.mu.Unlock()

	_, err := w.store.CompareAndSwap(w.id, version, func(m *LedgerMetadata) error {
		m.State = StateClosed
		m.LastEntryID = last
		return nil
	})
	if err != nil {
		if errors.Is(err, ErrVersionConflict) {
			return fmt.Errorf("%w: close lost metadata CAS", ErrLedgerFenced)
		}
		return err
	}
	w.mu.Lock()
	w.closeDone = true
	w.mu.Unlock()
	return nil
}
