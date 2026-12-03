package deltamain

import "sync/atomic"

// View is one immutable sandwich topology: Main + Delta1 + Delta2.
//
// A view itself never changes. The merge protocol publishes a brand new
// view and atomically swaps the database's global pointer; readers that
// already hold the old view keep using it until they release it. Layers
// may be shared between consecutive views (the active Delta2 becomes the
// next generation's Delta1), so reclamation is driven by view reference
// counts rather than layer reference counts.
type View struct {
	id     int64
	main   *ColumnSegment // immutable column segment, nil before first merge
	delta1 *DeltaLayer    // frozen merge input, nil while no merge is staged
	delta2 *DeltaLayer    // active row-oriented write buffer

	refs    atomic.Int64
	retired atomic.Bool
}

func newView(id int64, main *ColumnSegment, delta1, delta2 *DeltaLayer) *View {
	v := &View{id: id, main: main, delta1: delta1, delta2: delta2}
	v.refs.Store(1) // the database's global reference
	return v
}

// ID returns the topology generation id.
func (v *View) ID() int64 { return v.id }

// Main returns the columnar main segment, or nil before the first merge.
func (v *View) Main() *ColumnSegment { return v.main }

// Delta1 returns the frozen delta layer, or nil when no merge is staged.
func (v *View) Delta1() *DeltaLayer { return v.delta1 }

// Delta2 returns the active write buffer.
func (v *View) Delta2() *DeltaLayer { return v.delta2 }

// layers returns the search order newest->oldest. A point lookup walks
// this order and stops at the first layer admitting the row, which makes
// a key double-visible across layers impossible: the newest version
// always shadows older copies even while a merge is in flight.
func (v *View) layers() []layer {
	out := make([]layer, 0, 3)
	out = append(out, v.delta2)
	if v.delta1 != nil {
		out = append(out, v.delta1)
	}
	if v.main != nil {
		out = append(out, v.main)
	}
	return out
}

// get applies the unified MVCC visibility rule across every layer.
func (v *View) get(key string, readTS int64) ([]byte, bool) {
	for _, l := range v.layers() {
		if value, visible, present := l.lookupVisible(key, readTS); present {
			return value, visible
		}
	}
	return nil, false
}

// latestTouchTS returns the highest commit/delete timestamp touching key
// across all layers.
func (v *View) latestTouchTS(key string) int64 {
	var latest int64
	for _, l := range v.layers() {
		if ts := l.latestTouchTS(key); ts > latest {
			latest = ts
		}
	}
	return latest
}

// deleteKey tombstones the newest version of key at ts. Layers are
// probed newest->oldest so a row living in Main is never deleted while a
// fresher copy exists in Delta.
func (v *View) deleteKey(key string, ts int64) bool {
	for _, l := range v.layers() {
		if l.markLatestDeleted(key, ts) {
			return true
		}
	}
	return false
}

// scan returns every key visible at readTS exactly once.
//
// Layers are walked oldest->newest and rows in physical order, so the
// surviving entry per key is its newest physical version. Only that
// newest version is tested against the MVCC watermark; an older in-layer
// version can therefore never resurrect after the newest one was deleted,
// and a key can never appear twice.
func (v *View) scan(readTS int64) map[string][]byte {
	type candidate struct {
		layer layer
		pos   int
		value []byte
		ts    int64
	}
	latest := make(map[string]candidate)

	ingest := func(l layer) {
		for _, row := range l.rawRows() {
			// Rows committed after the read watermark do not exist for
			// this snapshot; they must not shadow an older visible row.
			if row.insertTS > readTS {
				continue
			}
			if cur, ok := latest[row.key]; ok && cur.ts >= row.insertTS {
				continue
			}
			latest[row.key] = candidate{
				layer: l, pos: row.pos, value: row.value, ts: row.insertTS,
			}
		}
	}

	if v.main != nil {
		ingest(v.main)
	}
	if v.delta1 != nil {
		ingest(v.delta1)
	}
	ingest(v.delta2)

	result := make(map[string][]byte, len(latest))
	for key, c := range latest {
		if c.layer.rowStateAt(c.pos, readTS) == rowStateVisible {
			result[key] = c.value
		}
	}
	return result
}

// Snapshot is a read handle pinned to one immutable view.
//
// It holds a reference on the view for its whole lifetime, guaranteeing
// that background merges cannot reclaim the layers underneath a running
// analytical scan. Close releases the pin.
type Snapshot struct {
	view   *View
	readTS int64
	closed atomic.Bool
	db     *DB
}

// ReadTS returns the logical read watermark captured when opened.
func (s *Snapshot) ReadTS() int64 { return s.readTS }

// ViewID returns the generation id of the pinned topology.
func (s *Snapshot) ViewID() int64 { return s.view.id }

// Get returns the value of key under snapshot isolation.
func (s *Snapshot) Get(key string) ([]byte, bool) {
	return s.view.get(key, s.readTS)
}

// Has reports whether key is visible to the snapshot.
func (s *Snapshot) Has(key string) bool {
	_, ok := s.Get(key)
	return ok
}

// Scan returns a full materialized view of all visible key/value pairs.
func (s *Snapshot) Scan() map[string][]byte {
	return s.view.scan(s.readTS)
}

// Count returns the number of distinct visible keys.
func (s *Snapshot) Count() int { return len(s.Scan()) }

// Close unpins the underlying view. It is safe to call more than once.
func (s *Snapshot) Close() {
	if s.closed.CompareAndSwap(false, true) {
		s.db.releaseView(s.view)
		s.db.openSnapshots.Add(-1)
	}
}

// acquire pins a view for a new reader.
func (db *DB) acquireView(v *View) {
	v.refs.Add(1)
}

// releaseView unpins a view and reclaims it once the database itself has
// retired it and no readers remain.
func (db *DB) releaseView(v *View) {
	if v.refs.Add(-1) == 0 {
		db.mu.Lock()
		db.reapRetiredLocked()
		db.mu.Unlock()
	}
}

// replaceViewLocked atomically publishes next as the global view and
// retires the previous one. Caller holds db.mu.
func (db *DB) replaceViewLocked(next *View) {
	old := db.view
	db.view = next
	old.retired.Store(true)
	// Release the single global reference that kept the published view
	// alive. Reader/snapshot pins (each acquired via acquireView) remain
	// and keep the view in the retired list until the last one closes.
	old.refs.Add(-1)
	db.retired = append(db.retired, old)
	db.reapRetiredLocked()
}

// reapRetiredLocked drops retired views whose last reference is gone.
// Caller holds db.mu.
func (db *DB) reapRetiredLocked() {
	kept := db.retired[:0]
	for _, v := range db.retired {
		if v.retired.Load() && v.refs.Load() == 0 {
			continue // unreachable: no reader or global pointer keeps it
		}
		kept = append(kept, v)
	}
	db.retired = kept
}
