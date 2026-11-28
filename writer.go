package bookkeeper

import (
	"errors"
	"fmt"
	"sync"
)

// WriterOptions controls a Writer.
type WriterOptions struct {
	// ManualAcks leaves successful dispatch results unrecorded until the
	// caller invokes DeliverAck. This makes acknowledgement ordering fully
	// deterministic in tests and models delayed network responses. Dispatch
	// failures are still reported to the writer immediately.
	ManualAcks bool

	// WriterToken is the fencing token used for every write. Zero means "use
	// the token already present in the supplied metadata" (normally zero for
	// a fresh ledger).
	WriterToken uint64

	// MaxEnsembleChanges bounds retry loops. Zero uses a default of 64.
	MaxEnsembleChanges int
}

type pendingEntry struct {
	id       EntryID
	data     []byte
	writeSet []BookieID

	dispatched map[BookieID]AddEntryResponse
	acks       map[BookieID]struct{}
	failures   map[BookieID]error
	confirmed  bool
	future     *WriteFuture
}

func (p *pendingEntry) inWriteSet(id BookieID) bool {
	for _, b := range p.writeSet {
		if b == id {
			return true
		}
	}
	return false
}

// Writer is the single-writer side of a ledger. It owns the monotonic entry
// id sequence, the current LAC, and all in-flight unconfirmed entries.
type Writer struct {
	mu       sync.Mutex
	ledgerID LedgerID
	cfg      Config
	meta     LedgerMetadata
	set      BookieSet
	token    uint64
	manual   bool
	maxSwap  int

	nextEntryID EntryID
	lac         EntryID
	pending     map[EntryID]*pendingEntry
	changes     int
	err         error
	closed      bool
	lacNotify   chan struct{}
}

// NewWriter constructs a writer over a fresh or previously fenced ledger
// snapshot. It starts at entry 0; a ledger being resumed after recovery should
// be closed and is opened with OpenReader instead.
func NewWriter(meta LedgerMetadata, set BookieSet, opts WriterOptions) (*Writer, error) {
	if err := meta.Validate(); err != nil {
		return nil, err
	}
	if meta.Closed {
		return nil, fmt.Errorf("%w: ledger %d", ErrLedgerClosed, meta.LedgerID)
	}
	if set == nil {
		return nil, fmt.Errorf("%w: nil bookie set", ErrInvalidLedger)
	}
	token := opts.WriterToken
	if token == 0 {
		token = meta.FenceToken
	}
	maxSwap := opts.MaxEnsembleChanges
	if maxSwap <= 0 {
		maxSwap = 64
	}
	return &Writer{
		ledgerID:    meta.LedgerID,
		cfg:         meta.Config,
		meta:        meta.Clone(),
		set:         set,
		token:       token,
		manual:      opts.ManualAcks,
		maxSwap:     maxSwap,
		nextEntryID: 0,
		lac:         -1,
		pending:     make(map[EntryID]*pendingEntry),
		lacNotify:   make(chan struct{}),
	}, nil
}

// LedgerID returns the ledger id.
func (w *Writer) LedgerID() LedgerID { return w.ledgerID }

// Config returns the quorum policy.
func (w *Writer) Config() Config { return w.cfg }

// LAC returns the current Last Add Confirmed, or -1 for an empty prefix.
func (w *Writer) LAC() EntryID {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.lac
}

// LastAddConfirmed is an alias for LAC.
func (w *Writer) LastAddConfirmed() EntryID { return w.LAC() }

// NextEntryID returns the id that the next Append will receive.
func (w *Writer) NextEntryID() EntryID {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.nextEntryID
}

// Err returns the terminal writer error, if any.
func (w *Writer) Err() error {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.err
}

// Metadata returns a deep copy of the current placement history.
func (w *Writer) Metadata() LedgerMetadata {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.meta.Clone()
}

// History returns all ensemble fragments accumulated so far.
func (w *Writer) History() []Fragment {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.meta.History()
}

// Append is an alias for AddEntry.
func (w *Writer) Append(data []byte) (*WriteFuture, error) {
	return w.AddEntry(data)
}

// AddEntry allocates the next strictly monotonic entry id, routes it using the
// current fragment, and writes it to Qw Bookies.
//
// In automatic mode the returned future is usually already complete when
// AddEntry returns. In manual mode it completes after DeliverAck supplies
// enough acknowledgements and all earlier entries are confirmed.
func (w *Writer) AddEntry(data []byte) (*WriteFuture, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.addEntryLocked(data)
}

func (w *Writer) addEntryLocked(data []byte) (*WriteFuture, error) {
	if w.closed {
		return nil, ErrWriterClosed
	}
	if w.err != nil {
		return nil, w.err
	}

	id := w.nextEntryID
	frag, ok := w.meta.FragmentFor(id)
	if !ok {
		return nil, fmt.Errorf("%w: no fragment covers entry %d", ErrInvalidLedger, id)
	}
	writeSet := RouteEntry(frag.Ensemble, id, w.cfg.Qw)
	if len(writeSet) != w.cfg.Qw {
		return nil, fmt.Errorf("%w: route for entry %d has %d bookies", ErrInvalidLedger, id, len(writeSet))
	}

	p := &pendingEntry{
		id:       id,
		data:     append([]byte(nil), data...),
		writeSet: writeSet,
		future:   newWriteFuture(id),
	}
	w.pending[id] = p
	w.nextEntryID++

	w.dispatchLocked(p)
	w.afterDispatchLocked()
	if w.err != nil {
		return nil, w.err
	}
	return p.future, nil
}

// Write is the synchronous convenience form of AddEntry. It waits until the
// entry is part of the durable LAC prefix. Do not use it in ManualAcks mode
// before delivering acknowledgements yourself.
func (w *Writer) Write(data []byte) (EntryID, error) {
	f, err := w.AddEntry(data)
	if err != nil {
		return -1, err
	}
	if err := f.Wait(); err != nil {
		return f.EntryID, err
	}
	return f.EntryID, nil
}

// DeliverAck records a successful acknowledgement from one Bookie. Repeated
// acknowledgements from the same Bookie count once. An ack is stale if it
// belongs to an older ensemble after an ensemble change.
func (w *Writer) DeliverAck(entryID EntryID, bookieID BookieID) error {
	w.mu.Lock()
	defer w.mu.Unlock()

	if w.err != nil {
		return w.err
	}
	if w.closed {
		return ErrWriterClosed
	}
	if entryID <= w.lac {
		// Already part of the confirmed prefix; idempotent.
		return nil
	}
	p, ok := w.pending[entryID]
	if !ok {
		return fmt.Errorf("%w: entry %d is not pending", ErrStaleAck, entryID)
	}
	if !p.inWriteSet(bookieID) {
		return fmt.Errorf("%w: entry %d bookie %s is not in the current write set",
			ErrStaleAck, entryID, bookieID)
	}
	resp, ok := p.dispatched[bookieID]
	if !ok || resp.Err != nil {
		return fmt.Errorf("%w: entry %d has no successful dispatch to %s",
			ErrStaleAck, entryID, bookieID)
	}
	w.recordAckLocked(p, bookieID)
	w.tryAdvanceLACLocked()
	return nil
}

// DeliverFailure reports a write failure that arrived after dispatch. The
// writer immediately seals the current fragment at LAC+1, replaces every
// failed Bookie in the current ensemble, and replays every in-flight entry
// with its original entry id.
func (w *Writer) DeliverFailure(entryID EntryID, bookieID BookieID, cause error) error {
	w.mu.Lock()
	defer w.mu.Unlock()

	if w.err != nil {
		return w.err
	}
	if w.closed {
		return ErrWriterClosed
	}
	if entryID <= w.lac {
		// The entry is already visible. Its mapping is frozen and a late
		// failure must not rewrite history.
		return nil
	}
	p, ok := w.pending[entryID]
	if !ok {
		return fmt.Errorf("%w: entry %d is not pending", ErrStaleAck, entryID)
	}
	if !p.inWriteSet(bookieID) {
		return fmt.Errorf("%w: entry %d bookie %s is not in the current write set",
			ErrStaleAck, entryID, bookieID)
	}
	if cause == nil {
		cause = ErrBookieDown
	}
	w.recordFailureLocked(p, bookieID, cause)
	w.afterDispatchLocked()
	if w.err != nil {
		return w.err
	}
	return nil
}

// PendingWriteSet returns the active Qw targets for an unconfirmed entry.
func (w *Writer) PendingWriteSet(entryID EntryID) ([]BookieID, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	p, ok := w.pending[entryID]
	if !ok {
		return nil, fmt.Errorf("%w: entry %d is not pending", ErrStaleAck, entryID)
	}
	return append([]BookieID(nil), p.writeSet...), nil
}

// PendingEntries returns the unconfirmed entry ids in ascending order.
func (w *Writer) PendingEntries() []EntryID {
	w.mu.Lock()
	defer w.mu.Unlock()
	out := make([]EntryID, 0, len(w.pending))
	for id := range w.pending {
		out = append(out, id)
	}
	for i := 1; i < len(out); i++ {
		for j := i; j > 0 && out[j] < out[j-1]; j-- {
			out[j], out[j-1] = out[j-1], out[j]
		}
	}
	return out
}

// WaitForLAC blocks until the writer's LAC reaches target or the writer fails.
func (w *Writer) WaitForLAC(target EntryID) error {
	for {
		w.mu.Lock()
		if target < 0 || w.lac >= target {
			w.mu.Unlock()
			return nil
		}
		if w.err != nil {
			err := w.err
			w.mu.Unlock()
			return err
		}
		if w.closed {
			w.mu.Unlock()
			return ErrWriterClosed
		}
		notify := w.lacNotify
		w.mu.Unlock()
		<-notify
	}
}

// Close seals the ledger at the current LAC. Any entry after the LAC is
// abandoned and its future receives ErrWriterClosed: by definition it was never
// visible to readers, so truncating it is safe.
func (w *Writer) Close() error {
	w.mu.Lock()
	defer w.mu.Unlock()

	if w.closed {
		return nil
	}
	if w.err != nil {
		w.closed = true
		return w.err
	}

	last := w.lac
	for id, p := range w.pending {
		if id > last {
			p.future.complete(ErrWriterClosed)
		}
	}
	w.pending = make(map[EntryID]*pendingEntry)

	frag, ok := w.meta.CurrentFragment()
	if !ok {
		w.closed = true
		return fmt.Errorf("%w: no current fragment", ErrInvalidLedger)
	}
	acks := 0
	var firstErr error
	for _, bid := range frag.Ensemble {
		bk, ok := w.set.Bookie(bid)
		if !ok {
			if firstErr == nil {
				firstErr = fmt.Errorf("%w: %s", ErrBookieNotFound, bid)
			}
			continue
		}
		resp := bk.CloseLedger(CloseLedgerRequest{
			LedgerID:    w.ledgerID,
			LastEntryID: last,
			WriterToken: w.token,
		})
		if resp.Err == nil {
			acks++
		} else if firstErr == nil {
			firstErr = resp.Err
		}
	}

	w.closed = true
	w.broadcastLocked()
	if acks < w.cfg.Qa {
		return fmt.Errorf("%w: %d of %d, first error: %v",
			ErrCloseQuorum, acks, len(frag.Ensemble), firstErr)
	}

	w.meta.Closed = true
	w.meta.LastEntryID = last
	lastIdx := len(w.meta.Fragments) - 1
	if last >= w.meta.Fragments[lastIdx].FirstEntryID {
		w.meta.Fragments[lastIdx].LastEntryID = last
	}
	return nil
}

func (w *Writer) dispatchLocked(p *pendingEntry) {
	p.dispatched = make(map[BookieID]AddEntryResponse, len(p.writeSet))
	for _, bid := range p.writeSet {
		if w.err != nil {
			return
		}
		var resp AddEntryResponse
		bk, ok := w.set.Bookie(bid)
		if !ok {
			resp.Err = fmt.Errorf("%w: %s", ErrBookieNotFound, bid)
		} else {
			resp = bk.AddEntry(AddEntryRequest{
				LedgerID:    w.ledgerID,
				EntryID:     p.id,
				Data:        append([]byte(nil), p.data...),
				LAC:         w.lac,
				WriterToken: w.token,
			})
		}
		p.dispatched[bid] = resp
		if w.manual {
			// In manual mode success is recorded by DeliverAck. A real
			// dispatch failure is known immediately and must still trigger
			// ensemble change.
			if resp.Err != nil {
				w.recordFailureLocked(p, bid, resp.Err)
			}
		} else if resp.Err != nil {
			w.recordFailureLocked(p, bid, resp.Err)
		} else {
			w.recordAckLocked(p, bid)
		}
	}
}

func (w *Writer) recordAckLocked(p *pendingEntry, bid BookieID) {
	if p.confirmed {
		return
	}
	if p.acks == nil {
		p.acks = make(map[BookieID]struct{})
	}
	if _, ok := p.acks[bid]; ok {
		return
	}
	p.acks[bid] = struct{}{}
	if len(p.acks) >= w.cfg.Qa {
		p.confirmed = true
	}
}

func (w *Writer) recordFailureLocked(p *pendingEntry, bid BookieID, err error) {
	if w.err != nil {
		return
	}
	if isFatalWriteError(err) {
		w.failLocked(w.fatalError(err))
		return
	}
	if p.failures == nil {
		p.failures = make(map[BookieID]error)
	}
	p.failures[bid] = err
}

func isFatalWriteError(err error) bool {
	return errors.Is(err, ErrFenced) ||
		errors.Is(err, ErrLedgerClosed) ||
		errors.Is(err, ErrEntryConflict) ||
		errors.Is(err, ErrEntryAlreadyConfirmed) ||
		errors.Is(err, ErrInvalidEntry) ||
		errors.Is(err, ErrInvalidLedger)
}

func (w *Writer) fatalError(err error) error {
	if errors.Is(err, ErrFenced) {
		return fmt.Errorf("%w: %v", ErrWriterFenced, err)
	}
	if errors.Is(err, ErrLedgerClosed) {
		return fmt.Errorf("%w: %v", ErrWriterClosed, err)
	}
	return fmt.Errorf("bookkeeper: unrecoverable write error: %w", err)
}

func (w *Writer) failLocked(err error) {
	if w.err == nil {
		w.err = err
	}
	for _, p := range w.pending {
		p.future.complete(w.err)
	}
	w.pending = make(map[EntryID]*pendingEntry)
	w.broadcastLocked()
}

func (w *Writer) broadcastLocked() {
	close(w.lacNotify)
	w.lacNotify = make(chan struct{})
}

func (w *Writer) afterDispatchLocked() {
	if w.err != nil {
		return
	}
	for w.hasActionableFailureLocked() {
		if err := w.changeEnsembleLocked(); err != nil {
			w.failLocked(err)
			return
		}
		if w.err != nil {
			return
		}
	}
	w.tryAdvanceLACLocked()
}

func (w *Writer) hasActionableFailureLocked() bool {
	for id, p := range w.pending {
		if id > w.lac && len(p.failures) > 0 {
			return true
		}
	}
	return false
}

func (w *Writer) changeEnsembleLocked() error {
	if w.changes >= w.maxSwap {
		return fmt.Errorf("%w: after %d changes", ErrTooManyEnsembleChanges, w.changes)
	}
	first := w.lac + 1
	frag, ok := w.meta.CurrentFragment()
	if !ok {
		return fmt.Errorf("%w: no current fragment", ErrInvalidLedger)
	}

	failed := make(map[BookieID]struct{})
	for id, p := range w.pending {
		if id < first {
			continue
		}
		for bid := range p.failures {
			failed[bid] = struct{}{}
		}
	}
	if len(failed) == 0 {
		return nil
	}

	newEnsemble, err := w.replaceBookiesLocked(frag.Ensemble, failed)
	if err != nil {
		return err
	}
	if err := w.meta.ChangeEnsemble(first, newEnsemble); err != nil {
		return err
	}
	w.changes++

	// Every entry at or after first is still unconfirmed from the reader's
	// point of view. Preserve ids and data, discard old acks, and replay all of
	// them into the new fragment.
	for id, p := range w.pending {
		if id < first {
			continue
		}
		newFrag, ok := w.meta.FragmentFor(id)
		if !ok {
			return fmt.Errorf("%w: no fragment for replayed entry %d", ErrInvalidLedger, id)
		}
		p.writeSet = RouteEntry(newFrag.Ensemble, id, w.cfg.Qw)
		p.dispatched = nil
		p.acks = nil
		p.failures = nil
		p.confirmed = false
		w.dispatchLocked(p)
		if w.err != nil {
			return nil
		}
	}
	return nil
}

func (w *Writer) replaceBookiesLocked(current []BookieID, failed map[BookieID]struct{}) ([]BookieID, error) {
	used := make(map[BookieID]struct{}, len(current))
	for _, bid := range current {
		used[bid] = struct{}{}
	}
	healthy := w.set.HealthyBookies()
	out := append([]BookieID(nil), current...)

	for i, bid := range current {
		if _, bad := failed[bid]; !bad {
			continue
		}
		replacement := BookieID("")
		for _, candidate := range healthy {
			if _, exists := used[candidate]; exists {
				continue
			}
			if _, bad := failed[candidate]; bad {
				continue
			}
			replacement = candidate
			break
		}
		if replacement == "" {
			return nil, fmt.Errorf("%w: cannot replace %s", ErrNoSpareBookie, bid)
		}
		out[i] = replacement
		used[replacement] = struct{}{}
	}
	return out, nil
}

func (w *Writer) tryAdvanceLACLocked() {
	if w.err != nil {
		return
	}
	advanced := false
	for {
		next := w.lac + 1
		p, ok := w.pending[next]
		if !ok || !p.confirmed {
			break
		}
		w.lac = next
		delete(w.pending, next)
		p.future.complete(nil)
		advanced = true
	}
	if advanced {
		w.broadcastLocked()
	}
}
