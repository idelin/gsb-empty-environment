package mvto

// SafeWatermark returns the timestamp at or below which old committed versions
// may be discarded. With active transactions it is the minimum active
// timestamp; with none it is the next unassigned timestamp.
func (db *DB) SafeWatermark() Timestamp {
	db.mu.Lock()
	defer db.mu.Unlock()
	return db.safeWatermarkLocked()
}

func (db *DB) safeWatermarkLocked() Timestamp {
	if len(db.active) == 0 {
		return db.nextSequence + 1
	}
	var min Timestamp
	first := true
	for t := range db.active {
		if first || t.ts < min {
			min = t.ts
			first = false
		}
	}
	return min
}

// CollectGarbage safely prunes old committed versions and returns the number
// removed.
//
// For each key it keeps:
//   - every uncommitted version, regardless of age;
//   - the newest committed version with WTS <= watermark; and
//   - every version with WTS > watermark.
//
// The retained floor is needed when an active transaction's chosen version is
// an uncommitted write that aborts, and when an active reader at exactly the
// watermark timestamp selects the newest visible version.
func (db *DB) CollectGarbage() int {
	db.mu.Lock()
	defer db.mu.Unlock()

	db.stats.gcRuns++
	watermark := db.safeWatermarkLocked()
	removed := 0

	for key, it := range db.items {
		floor := -1
		for i, v := range it.versions {
			if v.committed && v.wts <= watermark {
				floor = i
			}
		}

		if len(it.versions) == 0 {
			delete(db.items, key)
			continue
		}

		kept := make([]*version, 0, len(it.versions))
		for i, v := range it.versions {
			keep := !v.committed || v.wts > watermark || i == floor
			if keep {
				kept = append(kept, v)
			} else {
				removed++
			}
		}
		it.versions = kept
		if len(kept) == 0 {
			delete(db.items, key)
		}
	}

	// Reader records below the watermark cannot constrain any transaction
	// that is still able to run (all such writers have TS >= watermark). The
	// published RTS stays at its historical maximum; it is also harmless for
	// writers at or above the watermark.
	for _, it := range db.items {
		for _, v := range it.versions {
			v.purgeReadersBefore(watermark)
		}
	}

	db.stats.gcFreed += removed
	return removed
}

// GC is an alias for CollectGarbage.
func (db *DB) GC() int {
	return db.CollectGarbage()
}
