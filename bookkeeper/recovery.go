package bookkeeper

import (
	"errors"
	"fmt"
)

// ErrUndecidable is returned when recovery cannot safely determine the
// ledger tail: either not enough bookies could be fenced, or a
// recovery read found neither data nor Qw-Qa+1 explicit NoSuchEntry
// answers. The ledger is left unclosed rather than truncating data
// that may already have been acknowledged to a client.
var ErrUndecidable = errors.New("bookkeeper: cannot determine ledger tail, refusing to truncate")

// RecoverLedger fences and closes the ledger, returning its final
// lastEntryID. If the ledger is already closed it is a no-op.
//
// Protocol:
//  1. CAS the ledger state to IN_RECOVERY (fails if someone else
//     modified the metadata concurrently).
//  2. Fence the last fragment's ensemble and collect bookie LACs.
//     Every write quorum of the last fragment must have at least
//     Qw-Qa+1 fenced bookies, guaranteeing (pigeonhole) intersection
//     with any ack quorum the old writer may have assembled.
//  3. From maxLAC+1, recovery-read entries one by one: if any bookie
//     returns data, restore the entry to the full write quorum; if at
//     least Qw-Qa+1 bookies explicitly answer NoSuchEntry, the entry
//     was never acknowledged and the tail ends; otherwise abort with
//     ErrUndecidable.
//  4. Atomically CAS the ledger to CLOSED with the recovered tail.
func RecoverLedger(store MetadataStore, pool *BookiePool, id LedgerID) (int64, error) {
	meta, err := store.Read(id)
	if err != nil {
		return -1, err
	}
	if meta.State == StateClosed {
		return meta.LastEntryID, nil
	}
	if meta.State == StateOpen {
		meta, err = store.CompareAndSwap(id, meta.Version, func(m *LedgerMetadata) error {
			m.State = StateInRecovery
			return nil
		})
		if err != nil {
			return -1, err
		}
	}

	// Fence the last fragment and gather the maximum known LAC.
	lastFrag := meta.Fragments[len(meta.Fragments)-1]
	fenced := make(map[BookieID]bool)
	maxLAC := int64(-1)
	for _, bid := range lastFrag.Ensemble {
		b, ok := pool.Get(bid)
		if !ok {
			continue
		}
		lac, err := b.Fence(id)
		if err != nil {
			continue
		}
		fenced[bid] = true
		if lac > maxLAC {
			maxLAC = lac
		}
	}

	// Pigeonhole guard: each write quorum of the last fragment must
	// have at least Qw-Qa+1 fenced bookies, otherwise the old writer
	// could still assemble a disjoint ack quorum and commit a LAC we
	// would then truncate.
	need := meta.WriteQuorum - meta.AckQuorum + 1
	e := len(lastFrag.Ensemble)
	for start := 0; start < e; start++ {
		count := 0
		for i := 0; i < meta.WriteQuorum; i++ {
			if fenced[lastFrag.Ensemble[(start+i)%e]] {
				count++
			}
		}
		if count < need {
			return -1, fmt.Errorf("%w: only %d/%d bookies fenced in write quorum at ensemble offset %d",
				ErrUndecidable, count, need, start)
		}
	}

	// Recovery-read the tail one entry at a time.
	eid := maxLAC + 1
	for {
		frag := meta.FragmentFor(eid)
		if frag == nil {
			return -1, fmt.Errorf("bookkeeper: no fragment covers entry %d", eid)
		}
		quorum := writeSet(frag.Ensemble, meta.WriteQuorum, eid)

		var data []byte
		noSuch := 0
		for _, bid := range quorum {
			b, ok := pool.Get(bid)
			if !ok {
				continue
			}
			d, err := b.ReadEntry(id, eid)
			switch {
			case err == nil:
				data = d
			case errors.Is(err, ErrNoSuchEntry):
				noSuch++
			}
			if data != nil {
				break
			}
		}

		if data != nil {
			// The entry exists: it must be restored to the full write
			// quorum before we may acknowledge it in the sealed tail.
			if err := backfill(pool, quorum, id, eid, eid-1, data); err != nil {
				return -1, err
			}
			eid++
			continue
		}
		if noSuch >= need {
			// Qw-Qa+1 explicit NoSuchEntry answers prove (pigeonhole)
			// the entry never reached an ack quorum: the tail ends.
			break
		}
		return -1, fmt.Errorf("%w: entry %d has no readable copy and only %d/%d explicit NoSuchEntry answers",
			ErrUndecidable, eid, noSuch, need)
	}

	last := eid - 1
	if _, err := store.CompareAndSwap(id, meta.Version, func(m *LedgerMetadata) error {
		m.State = StateClosed
		m.LastEntryID = last
		return nil
	}); err != nil {
		return -1, err
	}
	return last, nil
}

// backfill restores an entry to every bookie of its write quorum,
// using the fence-bypassing recovery write path when available.
func backfill(pool *BookiePool, quorum []BookieID, id LedgerID, eid, lac int64, data []byte) error {
	for _, bid := range quorum {
		b, ok := pool.Get(bid)
		if !ok {
			return fmt.Errorf("bookkeeper: cannot restore entry %d to full write quorum: bookie %s missing from pool", eid, bid)
		}
		var err error
		if rb, ok := b.(RecoveryBookie); ok {
			err = rb.RecoveryAdd(id, eid, lac, data)
		} else {
			err = b.AddEntry(id, eid, lac, data)
		}
		if err != nil {
			return fmt.Errorf("bookkeeper: cannot restore entry %d to full write quorum: bookie %s: %w", eid, bid, err)
		}
	}
	return nil
}
