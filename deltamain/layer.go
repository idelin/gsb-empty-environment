package deltamain

import "sync"

// Entry is one logical row version held inside a store layer.
//
// Key is the primary key. InsertTS is the commit timestamp that created
// the version; a row is visible to a snapshot with read watermark readTS
// only when InsertTS <= readTS. Values are byte payloads: the column
// segment dictionary-encodes them, delta layers keep them inline.
type Entry struct {
	Key      string
	Value    []byte
	InsertTS int64
}

// rowState classifies one physical row against a read watermark.
type rowState int

const (
	rowStateVisible rowState = iota
	rowStateDeleted
	rowStateFuture
)

// rawRow is one immutable physical row exposed for scan materialization.
type rawRow struct {
	key      string
	value    []byte
	insertTS int64
	pos      int
}

// layer is the common read interface of the three sandwich layers.
type layer interface {
	// lookupVisible returns:
	//   value, true, true -> a visible version exists in this layer;
	//   nil, false, true   -> the key exists but is hidden (a deleted
	//                         newest version shadows the whole chain);
	//   nil, false, false  -> the key does not exist in this layer.
	lookupVisible(key string, readTS int64) (value []byte, visible, present bool)
	latestTouchTS(key string) int64
	markLatestDeleted(key string, ts int64) bool
	rawRows() []rawRow
	rowStateAt(pos int, readTS int64) rowState
	rows() int
	liveRows() int
}

// DeltaLayer is a row-oriented write buffer.
//
// Delta2 instances are active: Append keeps appending row versions as
// transactions commit. Delta1 instances are frozen: after Freeze no
// further row versions may be appended, while its independent delete
// bitmap remains available for tombstones issued by later transactions.
type DeltaLayer struct {
	id      int64
	mu      sync.RWMutex
	entries []Entry
	keyPos  map[string][]int
	del     *DeleteBitmap
	frozen  bool
}

// NewDeltaLayer creates an empty delta layer with the given layer id.
func NewDeltaLayer(id int64) *DeltaLayer {
	return &DeltaLayer{
		id:     id,
		keyPos: make(map[string][]int),
		del:    NewDeleteBitmap(0),
	}
}

// ID returns the layer identifier.
func (d *DeltaLayer) ID() int64 { return d.id }

// Freeze turns the layer into the read-only Delta1 of a new generation.
// Delete tombstones remain legal on a frozen layer.
func (d *DeltaLayer) Freeze() {
	d.mu.Lock()
	d.frozen = true
	d.mu.Unlock()
}

// Frozen reports whether the layer has been sealed for appends.
func (d *DeltaLayer) Frozen() bool {
	d.mu.RLock()
	defer d.mu.RUnlock()
	return d.frozen
}

// Append adds a committed row version. It panics on a frozen layer,
// because the sandwich protocol guarantees all new writes target Delta2.
func (d *DeltaLayer) Append(e Entry) int {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.frozen {
		panic("deltamain: append into frozen delta layer")
	}
	pos := len(d.entries)
	d.entries = append(d.entries, Entry{
		Key:      e.Key,
		Value:    cloneBytes(e.Value),
		InsertTS: e.InsertTS,
	})
	d.keyPos[e.Key] = append(d.keyPos[e.Key], pos)
	// Grow the bitmap while holding the delta lock and before the row is
	// reachable by readers, so concurrent scans never observe a bitmap
	// slice being reallocated.
	d.del.growTo(pos + 1)
	return pos
}

// Rows returns the physical number of row versions in the layer.
func (d *DeltaLayer) Rows() int {
	d.mu.RLock()
	defer d.mu.RUnlock()
	return len(d.entries)
}

func (d *DeltaLayer) rows() int { return d.Rows() }

// LiveRows returns the number of rows without a tombstone.
func (d *DeltaLayer) LiveRows() int {
	d.mu.RLock()
	defer d.mu.RUnlock()
	alive := 0
	for i := range d.entries {
		if !d.del.IsDeleted(i) {
			alive++
		}
	}
	return alive
}

func (d *DeltaLayer) liveRows() int { return d.LiveRows() }

// DeleteBitmap exposes the independent bitmap owned by this layer.
func (d *DeltaLayer) DeleteBitmap() *DeleteBitmap { return d.del }

// rowStateAt applies the unified MVCC predicate to one physical row.
func (d *DeltaLayer) rowStateAt(pos int, readTS int64) rowState {
	d.mu.RLock()
	if pos < 0 || pos >= len(d.entries) {
		d.mu.RUnlock()
		return rowStateFuture
	}
	insertTS := d.entries[pos].InsertTS
	d.mu.RUnlock()
	if insertTS > readTS {
		return rowStateFuture
	}
	if dts := d.del.deleteAt(pos); dts != 0 && dts <= readTS {
		return rowStateDeleted
	}
	return rowStateVisible
}

// lookupVisible walks the in-layer version chain newest->oldest.
//
// A deleted version shadows the entire chain so an older in-layer value
// can never resurrect; a version committed after the read watermark is
// skipped so an older snapshot time-travels to its prior version.
func (d *DeltaLayer) lookupVisible(key string, readTS int64) ([]byte, bool, bool) {
	d.mu.RLock()
	positions := d.keyPos[key]
	if len(positions) == 0 {
		d.mu.RUnlock()
		return nil, false, false
	}
	posCopy := append([]int(nil), positions...)
	d.mu.RUnlock()

	for idx := len(posCopy) - 1; idx >= 0; idx-- {
		pos := posCopy[idx]
		switch d.rowStateAt(pos, readTS) {
		case rowStateVisible:
			d.mu.RLock()
			val := cloneBytes(d.entries[pos].Value)
			d.mu.RUnlock()
			return val, true, true
		case rowStateDeleted:
			return nil, false, true
		case rowStateFuture:
			continue
		}
	}
	return nil, false, true
}

// latestTouchTS returns the highest timestamp of any insert or delete
// touching key in this layer, used for first-committer-wins detection.
func (d *DeltaLayer) latestTouchTS(key string) int64 {
	d.mu.RLock()
	posCopy := append([]int(nil), d.keyPos[key]...)
	d.mu.RUnlock()

	var latest int64
	for _, pos := range posCopy {
		d.mu.RLock()
		ts := d.entries[pos].InsertTS
		d.mu.RUnlock()
		if ts > latest {
			latest = ts
		}
		if dts := d.del.deleteAt(pos); dts > latest {
			latest = dts
		}
	}
	return latest
}

// markLatestDeleted tombstones the newest version of key at ts.
//
// Delete always targets the latest physical version regardless of its
// current bitmap state: a row updated twice and then deleted must carry
// its tombstone on the newest version, otherwise an older snapshot could
// resurrect an intermediate value.
func (d *DeltaLayer) markLatestDeleted(key string, ts int64) bool {
	d.mu.RLock()
	positions := d.keyPos[key]
	posCopy := append([]int(nil), positions...)
	d.mu.RUnlock()

	if len(posCopy) == 0 {
		return false
	}
	d.del.Mark(posCopy[len(posCopy)-1], ts)
	return true
}

// rawRows snapshots the physical rows in position order.
func (d *DeltaLayer) rawRows() []rawRow {
	d.mu.RLock()
	out := make([]rawRow, len(d.entries))
	for pos, e := range d.entries {
		out[pos] = rawRow{
			key:      e.Key,
			value:    cloneBytes(e.Value),
			insertTS: e.InsertTS,
			pos:      pos,
		}
	}
	d.mu.RUnlock()
	return out
}

func cloneBytes(b []byte) []byte {
	if b == nil {
		return nil
	}
	out := make([]byte, len(b))
	copy(out, b)
	return out
}

// SegOrigin records where a materialized column-segment row came from.
//
// During merge cutover deletes that raced with the heavy build are
// replayed onto the new segment; origin mapping lets the merge translate
// an old (layer, position) tombstone into the new segment position.
type SegOrigin struct {
	layerID int64
	pos     int
}

// ColumnSegment is the immutable, columnar Main Store.
//
// Rows are stored as parallel columns rather than row records: keys and
// timestamps each have their own vector, and values are dictionary
// encoded (each distinct payload stored once, rows holding a code).
// Merge produces a brand new segment; an existing segment is never
// mutated except for its independent delete bitmap.
type ColumnSegment struct {
	id       int64
	keyCol   []string
	codeCol  []int32
	insertTS []int64
	dict     [][]byte
	keyPos   map[string][]int
	del      *DeleteBitmap
	origin   []SegOrigin
	rowCount int
}

// NewColumnSegment assembles a column segment from staged rows.
//
// The merge builder supplies rows ordered oldest->newest and free of
// duplicate alive versions per key. The value dictionary is built here
// from the distinct payloads.
func NewColumnSegment(id int64, rows []Entry, origin []SegOrigin) *ColumnSegment {
	n := len(rows)
	seg := &ColumnSegment{
		id:       id,
		keyCol:   make([]string, n),
		codeCol:  make([]int32, n),
		insertTS: make([]int64, n),
		keyPos:   make(map[string][]int),
		del:      NewDeleteBitmap(n),
		origin:   origin,
		rowCount: n,
	}
	dictIndex := make(map[string]int32, n)
	for i, row := range rows {
		seg.keyCol[i] = row.Key
		seg.insertTS[i] = row.InsertTS
		dictKey := string(row.Value)
		code, ok := dictIndex[dictKey]
		if !ok {
			code = int32(len(seg.dict))
			dictIndex[dictKey] = code
			seg.dict = append(seg.dict, cloneBytes(row.Value))
		}
		seg.codeCol[i] = code
		seg.keyPos[row.Key] = append(seg.keyPos[row.Key], i)
	}
	return seg
}

// ID returns the segment identifier.
func (s *ColumnSegment) ID() int64 { return s.id }

// Rows returns the physical row count.
func (s *ColumnSegment) Rows() int { return s.rowCount }

func (s *ColumnSegment) rows() int { return s.rowCount }

// LiveRows returns rows without a tombstone.
func (s *ColumnSegment) LiveRows() int {
	alive := 0
	for i := 0; i < s.rowCount; i++ {
		if !s.del.IsDeleted(i) {
			alive++
		}
	}
	return alive
}

func (s *ColumnSegment) liveRows() int { return s.LiveRows() }

// DeleteBitmap exposes the independent bitmap owned by this segment.
func (s *ColumnSegment) DeleteBitmap() *DeleteBitmap { return s.del }

// DictionarySize reports how many distinct payloads the value column stores.
func (s *ColumnSegment) DictionarySize() int { return len(s.dict) }

func (s *ColumnSegment) valueAt(pos int) []byte {
	return cloneBytes(s.dict[s.codeCol[pos]])
}

func (s *ColumnSegment) rowStateAt(pos int, readTS int64) rowState {
	if pos < 0 || pos >= s.rowCount {
		return rowStateFuture
	}
	if s.insertTS[pos] > readTS {
		return rowStateFuture
	}
	if dts := s.del.deleteAt(pos); dts != 0 && dts <= readTS {
		return rowStateDeleted
	}
	return rowStateVisible
}

// lookupVisible mirrors the three-state semantics of the layer interface.
func (s *ColumnSegment) lookupVisible(key string, readTS int64) ([]byte, bool, bool) {
	positions := s.keyPos[key]
	if len(positions) == 0 {
		return nil, false, false
	}
	for idx := len(positions) - 1; idx >= 0; idx-- {
		pos := positions[idx]
		switch s.rowStateAt(pos, readTS) {
		case rowStateVisible:
			return s.valueAt(pos), true, true
		case rowStateDeleted:
			return nil, false, true
		case rowStateFuture:
			continue
		}
	}
	return nil, false, true
}

func (s *ColumnSegment) latestTouchTS(key string) int64 {
	var latest int64
	for _, pos := range s.keyPos[key] {
		if ts := s.insertTS[pos]; ts > latest {
			latest = ts
		}
		if dts := s.del.deleteAt(pos); dts > latest {
			latest = dts
		}
	}
	return latest
}
func (s *ColumnSegment) markLatestDeleted(key string, ts int64) bool {
	positions := s.keyPos[key]
	if len(positions) == 0 {
		return false
	}
	s.del.Mark(positions[len(positions)-1], ts)
	return true
}

func (s *ColumnSegment) rawRows() []rawRow {
	out := make([]rawRow, s.rowCount)
	for pos := 0; pos < s.rowCount; pos++ {
		out[pos] = rawRow{
			key:      s.keyCol[pos],
			value:    s.valueAt(pos),
			insertTS: s.insertTS[pos],
			pos:      pos,
		}
	}
	return out
}

// absorbCutoverDeletes replays tombstones that raced with the heavy build.
//
// deletedByLayer maps an old layer id to the bitmap snapshot captured at
// cutover. Every origin row whose old position is marked there must be
// marked in the new segment at the mapped position; origins not recorded
// (rows already dead during the build) are absent by design.
func (s *ColumnSegment) absorbCutoverDeletes(deletedByLayer map[int64]BitmapSnapshot) int {
	applied := 0
	for newPos, origin := range s.origin {
		bm, ok := deletedByLayer[origin.layerID]
		if !ok {
			continue
		}
		if bm.IsDeleted(origin.pos) && !s.del.IsDeleted(newPos) {
			s.del.Mark(newPos, bm.DeleteAt(origin.pos))
			applied++
		}
	}
	return applied
}
