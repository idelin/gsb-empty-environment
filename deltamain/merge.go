package deltamain

import (
	"sort"
	"time"
)

// MergeStats summarizes one Delta-to-Main merge.
type MergeStats struct {
	FromViewID       int64
	ToViewID         int64
	RowsMaterialized int
	TombstonesPurged int
	LateDeletes      int
	NewMainRows      int
}

// MergeHook is invoked by Merge after the heavy column segment has been
// built but before the atomic cutover. Tests use it to drive concurrent
// writes and deletes while the merge is in flight.
type MergeHook func()

// Merge performs one sandwich rotation without blocking Delta2 writes.
//
// The protocol has three phases:
//
//  1. Freeze (short critical section under commitMu+db.mu): the active
//     Delta2 is sealed and becomes Delta1; an empty Delta2 is published
//     in a new view so that committing transactions immediately append
//     into the fresh write buffer.
//  2. Build (no write-blocking lock): Main + frozen Delta1 are walked
//     against stable bitmap snapshots, dead tombstones are dropped and
//     surviving rows are materialized into a new immutable column
//     segment. Writes keep flowing into Delta2 the whole time.
//  3. Cutover (short critical section): commits are drained, delete
//     bitmaps are re-snapshotted, tombstones that raced with the build
//     are replayed onto the new segment via origin mapping, then the
//     global view pointer is atomically replaced. Old views stay alive
//     until every pinned snapshot releases them.
func (db *DB) Merge(hook MergeHook) (MergeStats, error) {
	// mergeMu serializes whole merges: at most one Delta1 may exist.
	db.mergeMu.Lock()
	defer db.mergeMu.Unlock()

	db.mu.Lock()
	if db.closed {
		db.mu.Unlock()
		return MergeStats{}, ErrClosed
	}
	if db.view.delta1 != nil {
		db.mu.Unlock()
		return MergeStats{}, ErrMergeInProgress
	}
	db.mu.Unlock()

	// ---------- Phase 1: freeze, publish fresh Delta2 ----------
	db.commitMu.Lock()
	db.mu.Lock()

	old := db.view
	if old.delta1 != nil {
		db.mu.Unlock()
		db.commitMu.Unlock()
		return MergeStats{}, ErrMergeInProgress
	}
	frozen := old.delta2
	frozen.Freeze()
	active := NewDeltaLayer(db.allocIDLocked())
	frozenView := newView(db.allocIDLocked(), old.main, frozen, active)
	db.replaceViewLocked(frozenView)

	db.mu.Unlock()
	db.commitMu.Unlock()

	// ---------- Phase 2: heavy build off the write path ----------
	db.mergesRunning.Add(1)
	segment, rowsIn, purged := db.buildSegment(frozenView)
	if hook != nil {
		hook()
	}
	db.mergesRunning.Add(-1)

	// ---------- Phase 3: quiesce, replay late deletes, cut over ----------
	db.commitMu.Lock()
	db.mu.Lock()

	// No commit can be in flight: commitMu blocks new ones and every
	// earlier committer has released it. Re-snapshot bitmaps to capture
	// deletes that landed while the heavy build was running.
	lateDeletes := 0
	deletedByLayer := make(map[int64]BitmapSnapshot, 2)
	if frozenView.main != nil {
		deletedByLayer[frozenView.main.id] = frozenView.main.del.Snapshot()
	}
	deletedByLayer[frozen.id] = frozen.del.Snapshot()
	if segment != nil {
		lateDeletes = segment.absorbCutoverDeletes(deletedByLayer)
	}

	// Defensive invariant: the Delta2 published at freeze is untouched
	// by the build and remains this generation's active write buffer.
	if frozenView.delta2 != active {
		db.mu.Unlock()
		db.commitMu.Unlock()
		panic("deltamain: active delta replaced during merge")
	}

	newView := newView(db.allocIDLocked(), segment, nil, active)
	db.replaceViewLocked(newView)

	db.mu.Unlock()
	db.commitMu.Unlock()

	stats := MergeStats{
		FromViewID:       old.id,
		ToViewID:         newView.id,
		RowsMaterialized: rowsIn,
		TombstonesPurged: purged,
		LateDeletes:      lateDeletes,
		NewMainRows:      segmentRows(segment),
	}
	db.mergesCompleted.Add(1)
	return stats, nil
}

// buildSegment constructs the new Main column segment from the old Main
// segment plus the frozen delta, dropping rows already dead at build
// time and keeping only the newest surviving version per key.
//
// No commit-blocking lock is held: bitmap snapshots make the tombstone
// reads stable while Delta2 accepts writes concurrently.
func (db *DB) buildSegment(v *View) (seg *ColumnSegment, rowsIn, purged int) {
	type staged struct {
		entry  Entry
		origin SegOrigin
	}

	var mainSnap, deltaSnap BitmapSnapshot
	if v.main != nil {
		mainSnap = v.main.del.Snapshot()
	}
	deltaSnap = v.delta1.del.Snapshot()

	// newestByKey keeps the newest staged version; rows are first
	// collected oldest->newest so later layers naturally override.
	newestByKey := make(map[string]staged)

	if v.main != nil {
		old := v.main
		for pos := 0; pos < old.rowCount; pos++ {
			rowsIn++
			if mainSnap.IsDeleted(pos) {
				purged++
				delete(newestByKey, old.keyCol[pos])
				continue
			}
			key := old.keyCol[pos]
			newestByKey[key] = staged{
				entry:  Entry{Key: key, Value: old.valueAt(pos), InsertTS: old.insertTS[pos]},
				origin: SegOrigin{layerID: old.id, pos: pos},
			}
		}
	}

	frozen := v.delta1
	frozen.mu.RLock()
	entries := make([]Entry, len(frozen.entries))
	copy(entries, frozen.entries)
	frozen.mu.RUnlock()

	for pos, row := range entries {
		rowsIn++
		if deltaSnap.IsDeleted(pos) {
			purged++
			// A tombstone in the newest layer kills every older copy.
			delete(newestByKey, row.Key)
			continue
		}
		newestByKey[row.Key] = staged{
			entry:  Entry{Key: row.Key, Value: cloneBytes(row.Value), InsertTS: row.InsertTS},
			origin: SegOrigin{layerID: frozen.id, pos: pos},
		}
	}

	if len(newestByKey) == 0 {
		return nil, rowsIn, purged
	}

	keys := make([]string, 0, len(newestByKey))
	for key := range newestByKey {
		keys = append(keys, key)
	}
	sort.Slice(keys, func(i, j int) bool {
		if newestByKey[keys[i]].entry.InsertTS != newestByKey[keys[j]].entry.InsertTS {
			return newestByKey[keys[i]].entry.InsertTS < newestByKey[keys[j]].entry.InsertTS
		}
		return keys[i] < keys[j]
	})

	rows := make([]Entry, 0, len(keys))
	origins := make([]SegOrigin, 0, len(keys))
	for _, key := range keys {
		s := newestByKey[key]
		rows = append(rows, s.entry)
		origins = append(origins, s.origin)
	}

	seg = NewColumnSegment(db.allocIDLocked(), rows, origins)
	return seg, rowsIn, purged
}

func segmentRows(s *ColumnSegment) int {
	if s == nil {
		return 0
	}
	return s.rowCount
}

// AutoMerge starts a background goroutine that runs Merge at interval
// whenever the active Delta2 is non-empty. Stop it with DB.Close.
func (db *DB) AutoMerge(interval time.Duration) {
	db.wg.Add(1)
	go func() {
		defer db.wg.Done()
		ticker := time.NewTicker(interval)
		defer ticker.Stop()
		for {
			select {
			case <-db.stopCh:
				return
			case <-ticker.C:
				db.mu.Lock()
				needMerge := db.view.delta2.Rows() > 0
				db.mu.Unlock()
				if !needMerge {
					continue
				}
				_, _ = db.Merge(nil)
			}
		}
	}()
}
