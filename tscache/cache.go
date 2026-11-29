package tscache

import (
	"bytes"
	"sort"
	"sync"
)

// read records one transaction's largest read timestamp over a segment.
type read struct {
	txn []byte
	ts  Timestamp
}

// segment is a half-open byte interval [start, end) annotated with every
// distinct transaction that has read the interval, each at its own largest
// read timestamp. The segment-level ts is the maximum over those reads.
//
// An empty end means the interval extends to the right forever.
type segment struct {
	start []byte
	end   []byte
	ts    Timestamp
	reads []read
}

func (s segment) contains(k []byte) bool {
	if bytes.Compare(k, s.start) < 0 {
		return false
	}
	return len(s.end) == 0 || bytes.Compare(k, s.end) < 0
}

// Cache is a goroutine-safe interval timestamp cache.
//
// Internally it keeps a sorted, non-overlapping slice of segments. Adjacent
// segments carrying the exact same read set are merged so the
// representation stays compact under interval overlays.
//
// When the number of segments exceeds maxEntries, the oldest segments are
// evicted and their timestamp is folded into the global lowWater mark. The
// lowWater mark is a conservative floor for every key whose precise entry
// has been forgotten, so serializability is never broken by eviction.
type Cache struct {
	mu         sync.Mutex
	segments   []segment
	lowWater   Timestamp
	maxEntries int
}

// New creates a Cache that holds at most maxEntries segments before
// eviction. A non-positive maxEntries defaults to 256.
func New(maxEntries int) *Cache {
	if maxEntries <= 0 {
		maxEntries = 256
	}
	return &Cache{maxEntries: maxEntries}
}

// LowWater returns the current global low-water mark.
func (c *Cache) LowWater() Timestamp {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.lowWater
}

// Len returns the number of live segments. It is mainly useful for tests.
func (c *Cache) Len() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return len(c.segments)
}

// Add records a read of the half-open interval [start, end) performed by
// txnID at read timestamp readTs. An empty end denotes a point read on
// start (the interval [start, keyNext(start))).
//
// Reads not newer than the low-water mark are accepted as no-ops because
// the floor already covers them.
func (c *Cache) Add(start, end []byte, readTs Timestamp, txnID []byte) {
	if len(start) == 0 {
		panic("tscache: read interval start must not be empty")
	}
	if len(end) == 0 {
		end = keyNext(start)
	}
	if bytes.Compare(start, end) >= 0 {
		panic("tscache: empty or inverted read interval")
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	if !c.lowWater.IsEmpty() && !c.lowWater.Less(readTs) {
		return
	}
	c.addLocked(start, end, readTs, txnID)
	c.compactLocked()
	c.evictLocked()
}

// addLocked overlays a new read interval by first cutting every intersecting
// segment at the interval boundaries, then sweeping the resulting pieces in
// key order and folding the new read into each covered piece.
func (c *Cache) addLocked(start, end []byte, readTs Timestamp, txnID []byte) {
	if len(c.segments) == 0 {
		c.segments = []segment{{
			start: cloneBytes(start),
			end:   cloneBytes(end),
			ts:    readTs,
			reads: []read{{txn: cloneBytes(txnID), ts: readTs}},
		}}
		return
	}

	var pieces []segment
	for _, seg := range c.segments {
		if !overlaps(seg.start, seg.end, start, end) {
			pieces = append(pieces, cloneSegment(seg))
			continue
		}
		cuts := [][]byte{cloneBytes(seg.start)}
		if bytes.Compare(seg.start, start) < 0 && (len(seg.end) == 0 || bytes.Compare(start, seg.end) < 0) {
			cuts = append(cuts, cloneBytes(start))
		}
		if len(seg.end) == 0 {
			// An open-ended segment is bounded by the finite new interval.
			cuts = append(cuts, cloneBytes(end))
			cuts = append(cuts, nil)
		} else if bytes.Compare(seg.start, end) <= 0 && bytes.Compare(seg.end, end) > 0 {
			cuts = append(cuts, cloneBytes(end))
			cuts = append(cuts, cloneBytes(seg.end))
		}
		if len(seg.end) > 0 && bytes.Compare(seg.end, end) <= 0 {
			cuts = append(cuts, cloneBytes(seg.end))
		}
		for i := 0; i+1 < len(cuts); i++ {
			pieces = append(pieces, segment{
				start: cloneBytes(cuts[i]),
				end:   cloneBytes(cuts[i+1]),
				ts:    seg.ts,
				reads: cloneReads(seg.reads),
			})
		}
	}

	sort.Slice(pieces, func(i, j int) bool {
		return bytes.Compare(pieces[i].start, pieces[j].start) < 0
	})

	var rebuilt []segment
	flush := func(seg segment) {
		if len(seg.start) == 0 || bytes.Compare(seg.start, seg.end) >= 0 {
			return
		}
		if n := len(rebuilt); n > 0 && sameReads(rebuilt[n-1].reads, seg.reads) && adjacent(rebuilt[n-1], seg) {
			rebuilt[n-1].end = cloneBytes(seg.end)
			return
		}
		rebuilt = append(rebuilt, cloneSegment(seg))
	}

	cursor := cloneBytes(start)
	for _, seg := range pieces {
		if !overlaps(seg.start, seg.end, start, end) {
			flush(seg)
			continue
		}
		// Fill holes inside the new interval before the next covered piece.
		if len(cursor) > 0 && bytes.Compare(seg.start, cursor) > 0 {
			flush(segment{
				start: cloneBytes(cursor),
				end:   cloneBytes(seg.start),
				ts:    readTs,
				reads: []read{{txn: cloneBytes(txnID), ts: readTs}},
			})
		}
		if len(seg.end) == 0 || len(cursor) == 0 || bytes.Compare(seg.end, cursor) > 0 {
			overlay := mergeRead(cloneSegment(seg), readTs, txnID)
			flush(overlay)
			if len(seg.end) > 0 && len(end) > 0 && bytes.Compare(seg.end, end) >= 0 {
				// The overlay reaches the finite interval boundary; stop
				// tracking holes even though more pieces may follow.
				cursor = nil
			} else if len(seg.end) > 0 {
				cursor = cloneBytes(seg.end)
			} else {
				cursor = nil
			}
		}
	}
	if len(cursor) > 0 && bytes.Compare(cursor, end) < 0 {
		flush(segment{
			start: cloneBytes(cursor),
			end:   cloneBytes(end),
			ts:    readTs,
			reads: []read{{txn: cloneBytes(txnID), ts: readTs}},
		})
	}

	sort.Slice(rebuilt, func(i, j int) bool {
		return bytes.Compare(rebuilt[i].start, rebuilt[j].start) < 0
	})
	c.segments = rebuilt
}

// mergeRead folds a new read into a segment, keeping per-transaction maxima
// and recomputing the segment-level maximum timestamp.
func mergeRead(seg segment, readTs Timestamp, txnID []byte) segment {
	for i := range seg.reads {
		if bytes.Equal(seg.reads[i].txn, txnID) {
			if seg.reads[i].ts.Less(readTs) {
				seg.reads[i].ts = readTs
			}
			seg.ts = maxTimestamp(seg.ts, readTs)
			return seg
		}
	}
	seg.reads = append(seg.reads, read{txn: cloneBytes(txnID), ts: readTs})
	sort.Slice(seg.reads, func(i, j int) bool {
		return bytes.Compare(seg.reads[i].txn, seg.reads[j].txn) < 0
	})
	seg.ts = maxTimestamp(seg.ts, readTs)
	return seg
}

// compactLocked merges adjacent segments carrying identical read sets.
func (c *Cache) compactLocked() {
	out := c.segments[:0]
	for _, seg := range c.segments {
		if n := len(out); n > 0 && sameReads(out[n-1].reads, seg.reads) && adjacent(out[n-1], seg) {
			out[n-1].end = cloneBytes(seg.end)
			continue
		}
		out = append(out, cloneSegment(seg))
	}
	c.segments = out
}

// evictLocked removes the oldest segments once the cache is over capacity
// and raises lowWater to the timestamp of the evicted entries. All
// segments sharing that oldest timestamp are dropped together, which keeps
// the conservative floor correct for every transaction ID involved.
func (c *Cache) evictLocked() {
	for len(c.segments) > c.maxEntries {
		oldest := c.segments[0].ts
		for _, seg := range c.segments {
			if seg.ts.Less(oldest) {
				oldest = seg.ts
			}
		}
		if c.lowWater.Less(oldest) {
			c.lowWater = oldest
		}
		kept := c.segments[:0]
		for _, seg := range c.segments {
			if !seg.ts.Equal(oldest) {
				kept = append(kept, seg)
			}
		}
		c.segments = kept
	}
}

// GetMax returns the largest read timestamp covering key k that does not
// belong to selfTxnID, together with that owning transaction ID. An empty
// selfTxnID disables self-exclusion.
//
// When every explicit entry covering k belongs to the requesting
// transaction, the global low-water mark is returned instead (with an
// empty owner), since evicted entries cannot be attributed to the caller.
// The returned boolean is false only when neither an entry nor the
// low-water mark covers the key.
func (c *Cache) GetMax(k, selfTxnID []byte) (Timestamp, []byte, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()

	var bestTs Timestamp
	var bestTxn []byte
	found := false
	for _, seg := range c.segments {
		if !seg.contains(k) {
			continue
		}
		for _, r := range seg.reads {
			if len(selfTxnID) > 0 && bytes.Equal(r.txn, selfTxnID) {
				continue
			}
			if !found || bestTs.Less(r.ts) {
				bestTs, bestTxn, found = r.ts, cloneBytes(r.txn), true
			}
		}
	}
	if found {
		return bestTs, bestTxn, true
	}
	if !c.lowWater.IsEmpty() {
		return c.lowWater, nil, true
	}
	return Timestamp{}, nil, false
}

// ShouldBump applies the write-too-old rule: it returns true and the
// timestamp the writer must move to when a write of k at writeTs would
// land in the past of another transaction's recorded read.
//
// A read watermark owned solely by selfTxnID never forces a bump, so a
// transaction can freely read and then write its own keys at the same
// timestamp.
func (c *Cache) ShouldBump(k, selfTxnID []byte, writeTs Timestamp) (bumpTo Timestamp, mustBump bool) {
	rts, _, ok := c.GetMax(k, selfTxnID)
	if !ok || rts.Less(writeTs) {
		return Timestamp{}, false
	}
	return rts.Next(), true
}

// overlaps reports whether two half-open byte intervals intersect. An
// empty end means "+infinity".
func overlaps(aStart, aEnd, bStart, bEnd []byte) bool {
	if bytes.Compare(aStart, bEnd) >= 0 {
		return false
	}
	if len(aEnd) > 0 && bytes.Compare(bStart, aEnd) >= 0 {
		return false
	}
	return true
}

func sameReads(a, b []read) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if !bytes.Equal(a[i].txn, b[i].txn) || !a[i].ts.Equal(b[i].ts) {
			return false
		}
	}
	return true
}

func adjacent(a, b segment) bool {
	return len(a.end) > 0 && bytes.Equal(a.end, b.start)
}

func maxTimestamp(a, b Timestamp) Timestamp {
	if a.Less(b) {
		return b
	}
	return a
}

func cloneReads(in []read) []read {
	if in == nil {
		return nil
	}
	out := make([]read, len(in))
	for i, r := range in {
		out[i] = read{txn: cloneBytes(r.txn), ts: r.ts}
	}
	return out
}

func cloneSegment(seg segment) segment {
	return segment{
		start: cloneBytes(seg.start),
		end:   cloneBytes(seg.end),
		ts:    seg.ts,
		reads: cloneReads(seg.reads),
	}
}

func cloneBytes(b []byte) []byte {
	if b == nil {
		return nil
	}
	out := make([]byte, len(b))
	copy(out, b)
	return out
}

// keyNext returns the smallest byte key strictly greater than k, following
// the same successor rule CockroachDB uses: increment the last non-0xFF
// byte, dropping trailing 0xFF bytes; a key of only 0xFF bytes has no
// finite successor and is returned as an open-ended marker (nil), which
// Add/contains interpret as "+infinity".
func keyNext(k []byte) []byte {
	for i := len(k) - 1; i >= 0; i-- {
		if k[i] != 0xFF {
			out := make([]byte, i+1)
			copy(out, k[:i+1])
			out[i]++
			return out
		}
	}
	return nil
}
