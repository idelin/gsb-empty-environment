package bookkeeper

import (
	"bytes"
	"errors"
	"fmt"
)

// Reader is the read-only owner of a ledger after takeover. Opening an open
// ledger performs FENCE, recovery-read, replica completion, and CLOSE; opening
// an already closed ledger only reads its frozen history.
type Reader struct {
	ledgerID LedgerID
	cfg      Config
	meta     LedgerMetadata
	set      BookieSet
	token    uint64
	lac      EntryID
}

type readCopy struct {
	bookie BookieID
	data   []byte
}

// OpenReader fences and recovers meta when necessary.
//
// Fencing succeeds only when at least E-Qw+1 Bookies of the latest ensemble
// acknowledge the FENCE. That set intersects every possible Qw write set, so an
// old writer cannot gather a quorum after takeover.
//
// Recovery starts at max(LAC) among the fence responses. For each following id
// it reads every Bookie in the owning fragment. A readable entry is completed
// to a full Qw write quorum. The first id for which E-Qw+1 Bookies answer
// NoSuchEntry is the truncation point: any confirmed entry would necessarily
// have Qw copies and therefore could not produce that many NoSuchEntry answers.
func OpenReader(meta LedgerMetadata, set BookieSet) (*Reader, error) {
	if err := meta.Validate(); err != nil {
		return nil, err
	}
	if set == nil {
		return nil, fmt.Errorf("%w: nil bookie set", ErrInvalidLedger)
	}
	r := &Reader{
		ledgerID: meta.LedgerID,
		cfg:      meta.Config,
		meta:     meta.Clone(),
		set:      set,
		token:    meta.FenceToken,
		lac:      meta.LastEntryID,
	}
	if meta.Closed {
		return r, nil
	}

	r.token = meta.FenceToken + 1
	lastFrag := meta.Fragments[len(meta.Fragments)-1]
	fenceAcks := 0
	maxLAC := EntryID(-1)
	var fenceErrs []error
	for _, bid := range lastFrag.Ensemble {
		bk, ok := set.Bookie(bid)
		if !ok {
			fenceErrs = append(fenceErrs, fmt.Errorf("%w: %s", ErrBookieNotFound, bid))
			continue
		}
		resp := bk.ReadLastAddConfirmed(ReadLastAddConfirmedRequest{
			LedgerID:    meta.LedgerID,
			Fence:       true,
			WriterToken: r.token,
		})
		if resp.Err != nil {
			if errors.Is(resp.Err, ErrFenced) {
				// A newer takeover already installed a higher token. Proceeding
				// with our older token could create two recoverers.
				return nil, fmt.Errorf("%w: %s reports a newer fence: %v",
					ErrFenceQuorum, bid, resp.Err)
			}
			fenceErrs = append(fenceErrs, resp.Err)
			continue
		}
		if !resp.Fenced {
			fenceErrs = append(fenceErrs, fmt.Errorf("bookkeeper: bookie %s did not fence ledger %d",
				bid, meta.LedgerID))
			continue
		}
		fenceAcks++
		if resp.LAC > maxLAC {
			maxLAC = resp.LAC
		}
	}
	if fenceAcks < meta.Config.FenceCoverage() {
		return nil, fmt.Errorf("%w: got %d fence acks, need %d: %v",
			ErrFenceQuorum, fenceAcks, meta.Config.FenceCoverage(), fenceErrs)
	}
	r.meta.FenceToken = r.token

	last := maxLAC
	recoveryLAC := maxLAC
	for next := maxLAC + 1; ; next++ {
		frag, ok := r.meta.FragmentFor(next)
		if !ok {
			// The final fragment is open-ended; if lookup still fails the
			// metadata is inconsistent.
			return nil, fmt.Errorf("%w: no fragment for recovery entry %d", ErrInvalidLedger, next)
		}

		var copies []readCopy
		noSuch := 0
		var otherErrs []error
		for _, bid := range frag.Ensemble {
			bk, ok := set.Bookie(bid)
			if !ok {
				otherErrs = append(otherErrs, fmt.Errorf("%w: %s", ErrBookieNotFound, bid))
				continue
			}
			resp := bk.ReadEntry(ReadEntryRequest{
				LedgerID:    meta.LedgerID,
				EntryID:     next,
				WriterToken: r.token,
				Recovery:    true,
			})
			switch {
			case resp.Err == nil:
				copies = append(copies, readCopy{bookie: bid, data: resp.Data})
			case errors.Is(resp.Err, ErrNoSuchEntry):
				noSuch++
			case errors.Is(resp.Err, ErrFenced):
				return nil, fmt.Errorf("%w: newer fence while reading entry %d on %s: %v",
					ErrFenceQuorum, next, bid, resp.Err)
			default:
				otherErrs = append(otherErrs, resp.Err)
			}
		}

		if len(copies) == 0 {
			if noSuch >= meta.Config.FenceCoverage() {
				// Full cover set says this id does not exist. Everything at
				// and after it is truncated, even if a later id has stray
				// copies from an out-of-order in-flight write.
				break
			}
			return nil, fmt.Errorf("%w: entry %d has no readable copy, %d NoSuchEntry, need %d: %v",
				ErrRecoveryAmbiguous, next, noSuch, meta.Config.FenceCoverage(), otherErrs)
		}

		data, err := consistentRecoveryData(next, copies)
		if err != nil {
			return nil, err
		}

		writeSet := RouteEntry(frag.Ensemble, next, meta.Config.Qw)
		written := 0
		var writeErrs []error
		for _, bid := range writeSet {
			bk, ok := set.Bookie(bid)
			if !ok {
				writeErrs = append(writeErrs, fmt.Errorf("%w: %s", ErrBookieNotFound, bid))
				continue
			}
			resp := bk.AddEntry(AddEntryRequest{
				LedgerID:    meta.LedgerID,
				EntryID:     next,
				Data:        append([]byte(nil), data...),
				LAC:         recoveryLAC,
				WriterToken: r.token,
				Recovery:    true,
			})
			if resp.Err == nil {
				written++
			} else if errors.Is(resp.Err, ErrFenced) {
				return nil, fmt.Errorf("%w: newer fence while repairing entry %d on %s: %v",
					ErrFenceQuorum, next, bid, resp.Err)
			} else {
				writeErrs = append(writeErrs, resp.Err)
			}
		}
		if written < meta.Config.Qw {
			return nil, fmt.Errorf("%w: entry %d replicated to %d of %d: %v",
				ErrRecoveryQuorum, next, written, meta.Config.Qw, writeErrs)
		}

		last = next
		recoveryLAC = next
	}

	closeAcks := 0
	var closeErrs []error
	for _, bid := range lastFrag.Ensemble {
		bk, ok := set.Bookie(bid)
		if !ok {
			closeErrs = append(closeErrs, fmt.Errorf("%w: %s", ErrBookieNotFound, bid))
			continue
		}
		resp := bk.CloseLedger(CloseLedgerRequest{
			LedgerID:    meta.LedgerID,
			LastEntryID: last,
			WriterToken: r.token,
		})
		if resp.Err == nil {
			closeAcks++
		} else if errors.Is(resp.Err, ErrFenced) {
			return nil, fmt.Errorf("%w: newer fence while closing on %s: %v",
				ErrFenceQuorum, bid, resp.Err)
		} else {
			closeErrs = append(closeErrs, resp.Err)
		}
	}
	if closeAcks < meta.Config.Qa {
		return nil, fmt.Errorf("%w: got %d close acks, need %d: %v",
			ErrCloseQuorum, closeAcks, meta.Config.Qa, closeErrs)
	}

	r.meta.Closed = true
	r.meta.LastEntryID = last
	lastIdx := len(r.meta.Fragments) - 1
	if last >= r.meta.Fragments[lastIdx].FirstEntryID {
		r.meta.Fragments[lastIdx].LastEntryID = last
	}
	r.lac = last
	return r, nil
}

func consistentRecoveryData(entryID EntryID, copies []readCopy) ([]byte, error) {
	data := copies[0].data
	for _, c := range copies[1:] {
		if !bytes.Equal(data, c.data) {
			return nil, fmt.Errorf("%w: ledger entry %d differs between %s and %s",
				ErrInconsistentEntry, entryID, copies[0].bookie, c.bookie)
		}
	}
	return append([]byte(nil), data...), nil
}

// LedgerID returns the ledger id.
func (r *Reader) LedgerID() LedgerID { return r.ledgerID }

// Config returns the quorum policy.
func (r *Reader) Config() Config { return r.cfg }

// LastEntryID returns the frozen final entry id, or -1 for an empty ledger.
func (r *Reader) LastEntryID() EntryID { return r.meta.LastEntryID }

// LAC returns the recovered Last Add Confirmed, which equals LastEntryID after
// takeover.
func (r *Reader) LAC() EntryID { return r.lac }

// LastAddConfirmed is an alias for LAC.
func (r *Reader) LastAddConfirmed() EntryID { return r.LAC() }

// FenceToken returns the token installed by this reader (or the pre-existing
// token when the ledger was already closed).
func (r *Reader) FenceToken() uint64 { return r.token }

// Metadata returns the frozen metadata snapshot, including full fragment
// history.
func (r *Reader) Metadata() LedgerMetadata { return r.meta.Clone() }

// ReadEntry reads one entry using the historical fragment that owned it at
// write time. It first tries the entry's routed Qw set, then the rest of the
// fragment ensemble.
func (r *Reader) ReadEntry(entryID EntryID) ([]byte, error) {
	if entryID < 0 {
		return nil, fmt.Errorf("%w: %d", ErrInvalidEntry, entryID)
	}
	if r.meta.Closed && entryID > r.meta.LastEntryID {
		return nil, fmt.Errorf("%w: ledger %d entry %d > last %d",
			ErrNoSuchEntry, r.ledgerID, entryID, r.meta.LastEntryID)
	}
	frag, ok := r.meta.FragmentFor(entryID)
	if !ok {
		return nil, fmt.Errorf("%w: ledger %d entry %d has no fragment",
			ErrNoSuchEntry, r.ledgerID, entryID)
	}

	order := RouteEntry(frag.Ensemble, entryID, r.cfg.Qw)
	seen := make(map[BookieID]struct{}, len(frag.Ensemble))
	for _, bid := range order {
		seen[bid] = struct{}{}
	}
	for _, bid := range frag.Ensemble {
		if _, ok := seen[bid]; !ok {
			order = append(order, bid)
		}
	}

	var firstErr error
	for _, bid := range order {
		bk, ok := r.set.Bookie(bid)
		if !ok {
			if firstErr == nil {
				firstErr = fmt.Errorf("%w: %s", ErrBookieNotFound, bid)
			}
			continue
		}
		resp := bk.ReadEntry(ReadEntryRequest{
			LedgerID:    r.ledgerID,
			EntryID:     entryID,
			WriterToken: r.token,
		})
		if resp.Err == nil {
			return append([]byte(nil), resp.Data...), nil
		}
		if !errors.Is(resp.Err, ErrNoSuchEntry) && firstErr == nil {
			firstErr = resp.Err
		}
	}
	if firstErr != nil {
		return nil, firstErr
	}
	return nil, fmt.Errorf("%w: ledger %d entry %d", ErrNoSuchEntry, r.ledgerID, entryID)
}

// ReadEntries reads the inclusive range [from, to].
func (r *Reader) ReadEntries(from, to EntryID) ([][]byte, error) {
	if from < 0 || to < from {
		return nil, fmt.Errorf("%w: range [%d,%d]", ErrInvalidEntry, from, to)
	}
	out := make([][]byte, 0, to-from+1)
	for id := from; id <= to; id++ {
		data, err := r.ReadEntry(id)
		if err != nil {
			return nil, err
		}
		out = append(out, data)
	}
	return out, nil
}

// Close is a no-op for a read-only handle and exists for symmetry.
func (r *Reader) Close() error { return nil }
