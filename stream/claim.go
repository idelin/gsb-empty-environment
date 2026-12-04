package stream

import (
	"sort"
	"time"
)

// ClaimOptions carries the XCLAIM modifiers.
type ClaimOptions struct {
	// MinIdle is the minimum idle time a pending entry must have to be
	// claimable. Zero means every pending entry qualifies.
	MinIdle time.Duration
	// Idle sets the new idle time relative to now: the recorded delivery
	// time becomes now-Idle. Mutually exclusive with Time.
	Idle *time.Duration
	// Time sets the new delivery time to an explicit unix-millisecond value.
	// Mutually exclusive with Idle.
	Time *int64
	// RetryCount overrides the delivery counter instead of incrementing it.
	RetryCount *int64
	// Force mirrors FORCE: entries absent from the PEL are created provided
	// the underlying stream entry still exists.
	Force bool
	// JustID mirrors JUSTID: only IDs are returned, payloads are omitted.
	JustID bool
}

// ClaimResult is the outcome of an XCLAIM call. Deleted lists ghost PEL
// entries whose stream entry had been removed by XDEL/XTRIM: they were
// purged from both PELs instead of being transferred.
type ClaimResult struct {
	IDs     []ID
	Entries []Entry
	Deleted []ID
}

// AutoClaimOptions carries the XAUTOCLAIM modifiers.
type AutoClaimOptions struct {
	// Count bounds how many PEL entries a single call scans. <= 0 defaults
	// to 100, mirroring Redis.
	Count int64
	// MinIdle is the minimum idle time required for a transfer.
	MinIdle time.Duration
	// Idle / Time / RetryCount / JustID behave as in ClaimOptions.
	Idle       *time.Duration
	Time       *int64
	RetryCount *int64
	JustID     bool
}

// AutoClaimResult is the outcome of an XAUTOCLAIM call. NextCursor is 0-0
// when the whole PEL has been scanned; otherwise feed it back into the next
// call to continue the scan.
type AutoClaimResult struct {
	NextCursor ID
	IDs        []ID
	Entries    []Entry
	Deleted    []ID
}

// resolveDeliveryTime computes the delivery time to stamp on claimed
// entries, validating that IDLE and TIME are not combined. The caller holds
// s.mu.
func (s *Stream) resolveDeliveryTimeLocked(optsIdle *time.Duration, optsTime *int64) (int64, error) {
	if optsIdle != nil && optsTime != nil {
		return 0, ErrConflict
	}
	now := s.nowMsLocked()
	switch {
	case optsIdle != nil:
		return now - optsIdle.Milliseconds(), nil
	case optsTime != nil:
		return *optsTime, nil
	default:
		return now, nil
	}
}

// XClaim implements XCLAIM. Each requested ID is transferred to consumer when
// it is pending, still present in the stream and idle for at least
// opts.MinIdle. Ghost PEL entries are purged and reported via Deleted.
func (s *Stream) XClaim(group, consumer string, ids []ID, opts ClaimOptions) (ClaimResult, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	g, ok := s.groups[group]
	if !ok {
		return ClaimResult{}, ErrGroupNotFound
	}

	deliveryTime, err := s.resolveDeliveryTimeLocked(opts.Idle, opts.Time)
	if err != nil {
		return ClaimResult{}, err
	}
	now := s.nowMsLocked()
	target := s.touchConsumerLocked(g, consumer, now)
	minIdleMs := opts.MinIdle.Milliseconds()

	var res ClaimResult
	for _, id := range ids {
		pe, pending := g.pel[id]
		created := false
		if !pending {
			if !opts.Force {
				// Without FORCE, IDs that are not in the PEL are skipped.
				continue
			}
			if !s.entryExistsLocked(id) {
				// FORCE cannot fabricate a NPE for a missing stream entry.
				continue
			}
			pe = &pendingEntry{id: id, deliveryCount: 0}
			g.pel[id] = pe
			created = true
		} else if now-pe.deliveryTime < minIdleMs {
			// Not idle long enough: silently skip.
			continue
		}

		if !s.entryExistsLocked(id) {
			// Ghost PEL entry: purge it from the global and owner PELs.
			if owner, ok := g.consumers[pe.consumer]; ok {
				delete(owner.pending, id)
			}
			delete(g.pel, id)
			res.Deleted = append(res.Deleted, id)
			continue
		}

		if owner, ok := g.consumers[pe.consumer]; ok && owner != target {
			delete(owner.pending, id)
		}
		pe.consumer = target.name
		pe.deliveryTime = deliveryTime
		switch {
		case opts.RetryCount != nil:
			pe.deliveryCount = *opts.RetryCount
		case created:
			// A FORCE-created NPE starts at zero deliveries; this claim is
			// its first recorded delivery.
			pe.deliveryCount = 1
		default:
			pe.deliveryCount++
		}
		target.pending[id] = pe

		res.IDs = append(res.IDs, id)
		if !opts.JustID {
			res.Entries = append(res.Entries, Entry{
				ID:     id,
				Values: cloneStrings(s.values[id]),
			})
		}
	}
	return res, nil
}

// parseCursorID accepts either a full "<ms>-<seq>" ID or a bare millisecond
// number (treated as "<ms>-0"), as used by XAUTOCLAIM cursors.
func parseCursorID(cursor string) (ID, error) {
	if id, err := ParseID(cursor); err == nil {
		return id, nil
	}
	id, err := ParseID(cursor + "-0")
	if err != nil {
		return ID{}, ErrInvalidID
	}
	return id, nil
}

// XAutoClaim implements XAUTOCLAIM. It scans the group-global PEL starting at
// cursor, transfers every sufficiently idle entry whose stream entry still
// exists to consumer, purges ghost entries, and returns the cursor to resume
// the scan (0-0 once the PEL has been fully scanned).
func (s *Stream) XAutoClaim(group, consumer, cursor string, opts AutoClaimOptions) (AutoClaimResult, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	g, ok := s.groups[group]
	if !ok {
		return AutoClaimResult{}, ErrGroupNotFound
	}

	start, err := parseCursorID(cursor)
	if err != nil {
		return AutoClaimResult{}, err
	}

	deliveryTime, err := s.resolveDeliveryTimeLocked(opts.Idle, opts.Time)
	if err != nil {
		return AutoClaimResult{}, err
	}
	now := s.nowMsLocked()
	target := s.touchConsumerLocked(g, consumer, now)

	count := opts.Count
	if count <= 0 {
		count = 100
	}
	minIdleMs := opts.MinIdle.Milliseconds()

	// Snapshot the PEL keys in scan order. Mutations during the scan do not
	// affect the correctness of the returned continuation cursor.
	ids := make([]ID, 0, len(g.pel))
	for id := range g.pel {
		if id.Compare(start) >= 0 {
			ids = append(ids, id)
		}
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i].Less(ids[j]) })

	var res AutoClaimResult
	scanned := int64(0)
	for ; scanned < count && scanned < int64(len(ids)); scanned++ {
		id := ids[scanned]
		pe := g.pel[id]

		if !s.entryExistsLocked(id) {
			// Ghost: purge from the global and owner consumer PELs.
			if owner, ok := g.consumers[pe.consumer]; ok {
				delete(owner.pending, id)
			}
			delete(g.pel, id)
			res.Deleted = append(res.Deleted, id)
			continue
		}

		if now-pe.deliveryTime < minIdleMs {
			continue
		}

		if owner, ok := g.consumers[pe.consumer]; ok && owner != target {
			delete(owner.pending, id)
		}
		pe.consumer = target.name
		pe.deliveryTime = deliveryTime
		if opts.RetryCount != nil {
			pe.deliveryCount = *opts.RetryCount
		} else {
			pe.deliveryCount++
		}
		target.pending[id] = pe

		res.IDs = append(res.IDs, id)
		if !opts.JustID {
			res.Entries = append(res.Entries, Entry{
				ID:     id,
				Values: cloneStrings(s.values[id]),
			})
		}
	}

	if int(scanned) < len(ids) {
		res.NextCursor = ids[scanned]
	} else {
		res.NextCursor = ZeroID
	}
	return res, nil
}
