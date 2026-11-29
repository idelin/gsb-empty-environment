package bookkeeper

import "errors"

// Reader reads entries from a ledger, routing each entry through the
// fragment that was active when it was written, so reads stay
// consistent across ensemble changes.
type Reader struct {
	pool *BookiePool
	meta *LedgerMetadata
}

// OpenReader opens a ledger for reading. The ledger may be open,
// in-recovery or closed; for closed ledgers LastEntryID reports the
// sealed tail.
func OpenReader(store MetadataStore, pool *BookiePool, id LedgerID) (*Reader, error) {
	meta, err := store.Read(id)
	if err != nil {
		return nil, err
	}
	return &Reader{pool: pool, meta: meta}, nil
}

// Metadata returns a snapshot of the ledger metadata seen by the reader.
func (r *Reader) Metadata() *LedgerMetadata { return r.meta.clone() }

// Closed reports whether the ledger was closed when the reader opened it.
func (r *Reader) Closed() bool { return r.meta.State == StateClosed }

// LastEntryID returns the sealed tail of a closed ledger.
func (r *Reader) LastEntryID() int64 { return r.meta.LastEntryID }

// Read returns the payload of entry eid, trying every bookie of the
// entry's write quorum in its owning fragment.
func (r *Reader) Read(eid int64) ([]byte, error) {
	frag := r.meta.FragmentFor(eid)
	if frag == nil {
		return nil, ErrNoSuchEntry
	}
	var lastErr error
	for _, bid := range writeSet(frag.Ensemble, r.meta.WriteQuorum, eid) {
		b, ok := r.pool.Get(bid)
		if !ok {
			continue
		}
		data, err := b.ReadEntry(r.meta.LedgerID, eid)
		if err == nil {
			return data, nil
		}
		if !errors.Is(err, ErrNoSuchEntry) {
			lastErr = err
		}
	}
	if lastErr != nil {
		return nil, lastErr
	}
	return nil, ErrNoSuchEntry
}

// ReadLAC polls the bookies of the last fragment and returns the
// maximum reported LAC, i.e. the readable tail of an open ledger.
func (r *Reader) ReadLAC() (int64, error) {
	frag := r.meta.Fragments[len(r.meta.Fragments)-1]
	maxLAC := int64(-1)
	answered := false
	for _, bid := range frag.Ensemble {
		b, ok := r.pool.Get(bid)
		if !ok {
			continue
		}
		lac, err := b.ReadLAC(r.meta.LedgerID)
		if err != nil {
			continue
		}
		answered = true
		if lac > maxLAC {
			maxLAC = lac
		}
	}
	if !answered {
		return -1, ErrBookieDown
	}
	return maxLAC, nil
}
