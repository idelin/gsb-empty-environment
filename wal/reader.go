package wal

import (
	"errors"
	"fmt"
	"math"
	"sort"
)

// Snapshot is a read transaction pinned to the mxFrame value recorded in an
// aReadMark slot. It must be released with EndRead (or Close) when finished.
type Snapshot struct {
	wal      *WAL
	slot     int
	mxFrame  uint32
	epoch    uint64
	released bool
}

// MxFrame returns the snapshot boundary; only frames <= this value are
// visible to ReadPage.
func (s *Snapshot) MxFrame() uint32 { return s.mxFrame }

// Slot returns the aReadMark slot index backing the snapshot.
func (s *Snapshot) Slot() int { return s.slot }

// BeginRead opens a read transaction at the current mxFrame. It first tries to
// share an existing aReadMark slot whose boundary equals mxFrame; otherwise it
// allocates a free slot. With no frames yet, the snapshot reads directly from
// the main database and occupies no slot.
func (w *WAL) BeginRead() (*Snapshot, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.closed {
		return nil, ErrClosed
	}

	snap := &Snapshot{wal: w, mxFrame: w.mxFrame, epoch: w.epoch, slot: -1}
	if w.mxFrame == 0 {
		return snap, nil
	}

	for i := range w.slots {
		if w.slots[i].refcount > 0 && w.slots[i].mxFrame == w.mxFrame {
			w.slots[i].refcount++
			snap.slot = i
			return snap, nil
		}
	}
	for i := range w.slots {
		if w.slots[i].refcount == 0 {
			w.slots[i].mxFrame = w.mxFrame
			w.slots[i].refcount = 1
			snap.slot = i
			return snap, nil
		}
	}
	return nil, ErrNoReadMark
}

// EndRead releases the snapshot's read-mark slot.
func (s *Snapshot) EndRead() error {
	if s.released {
		return nil
	}
	s.released = true
	if s.slot < 0 {
		return nil
	}
	w := s.wal
	w.mu.Lock()
	defer w.mu.Unlock()
	slot := &w.slots[s.slot]
	if slot.refcount <= 0 {
		return fmt.Errorf("wal: read-mark slot %d already free", s.slot)
	}
	slot.refcount--
	if slot.refcount == 0 {
		slot.mxFrame = 0
	}
	return nil
}

// Close is an alias for EndRead.
func (s *Snapshot) Close() error { return s.EndRead() }

// ReadPage returns the newest version of pgno visible within the snapshot.
// Only frames <= MxFrame are considered; if none exists, the page is read
// from the main database file instead.
func (s *Snapshot) ReadPage(pgno uint32, buf []byte) error {
	w := s.wal
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.closed {
		return ErrClosed
	}
	if s.epoch != w.epoch {
		return ErrSnapshotStale
	}
	if uint32(len(buf)) != w.pageSize {
		return fmt.Errorf("wal: ReadPage buffer size %d, want %d", len(buf), w.pageSize)
	}

	if frameNo, ok := w.latestFrameLocked(pgno, s.mxFrame); ok {
		rec := &w.frames[frameNo-1]
		copy(buf, rec.page)
		return nil
	}
	if err := w.db.ReadPage(pgno, buf); err != nil {
		if errors.Is(err, ErrPageNotFound) {
			return ErrPageNotFound
		}
		return err
	}
	return nil
}

// latestFrameLocked returns the greatest frame touching pgno with frame <=
// bound. The history slice is kept sorted ascending by construction.
func (w *WAL) latestFrameLocked(pgno, bound uint32) (uint32, bool) {
	frames := w.history[pgno]
	i := sort.Search(len(frames), func(i int) bool { return frames[i] > bound })
	if i == 0 {
		return 0, false
	}
	return frames[i-1], true
}

// mxSafeFrameLocked computes the largest frame that may be checkpointed
// without overwriting a page still needed by an active reader: the minimum
// boundary over all occupied aReadMark slots. With no readers it returns
// math.MaxUint32, meaning the whole WAL is safe.
func (w *WAL) mxSafeFrameLocked() uint32 {
	safe := uint32(math.MaxUint32)
	for i := range w.slots {
		if w.slots[i].refcount > 0 && w.slots[i].mxFrame < safe {
			safe = w.slots[i].mxFrame
		}
	}
	return safe
}

// MxSafeFrame exposes the reader-constrained safe checkpoint upper bound.
func (w *WAL) MxSafeFrame() uint32 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.mxSafeFrameLocked()
}

// ReadMarks returns a copy of the five read-mark slot boundaries.
func (w *WAL) ReadMarks() [ReadMarkCount]uint32 {
	w.mu.Lock()
	defer w.mu.Unlock()
	var marks [ReadMarkCount]uint32
	for i := range w.slots {
		if w.slots[i].refcount > 0 {
			marks[i] = w.slots[i].mxFrame
		}
	}
	return marks
}

// PageIndex returns a copy of the current pgno -> latestFrame index over all
// committed frames.
func (w *WAL) PageIndex() map[uint32]uint32 {
	w.mu.Lock()
	defer w.mu.Unlock()
	idx := make(map[uint32]uint32, len(w.history))
	for pgno, frames := range w.history {
		if len(frames) > 0 {
			idx[pgno] = frames[len(frames)-1]
		}
	}
	return idx
}
