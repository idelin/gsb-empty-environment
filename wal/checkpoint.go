package wal

import "fmt"

// CheckpointMode selects one of the four SQLite checkpoint behaviours.
type CheckpointMode int

const (
	// Passive checkpoints as much as possible without waiting for readers.
	Passive CheckpointMode = iota
	// Full requires every frame to be copied back; it fails if a reader blocks.
	Full
	// Restart behaves like Full and additionally restarts the WAL when clear.
	Restart
	// Truncate behaves like Restart and additionally truncates the WAL to 0.
	Truncate
)

// String returns the canonical SQLite checkpoint mode name.
func (m CheckpointMode) String() string {
	switch m {
	case Passive:
		return "PASSIVE"
	case Full:
		return "FULL"
	case Restart:
		return "RESTART"
	case Truncate:
		return "TRUNCATE"
	default:
		return fmt.Sprintf("CheckpointMode(%d)", int(m))
	}
}

// CheckpointResult reports the progress of a checkpoint run.
type CheckpointResult struct {
	Mode              CheckpointMode
	MxFrame           uint32 // total valid frames at checkpoint start
	MxSafeFrame       uint32 // reader-constrained safe upper bound
	Checkpointed      uint32 // frames copied back during this call
	TotalCheckpointed uint32 // cumulative frames now present in the main DB
	Busy              bool   // true if FULL/RESTART/TRUNCATE could not finish
	Restarted         bool   // true if the WAL was restarted (salt rotated)
	Truncated         bool   // true if the WAL file was truncated to zero
}

// Checkpoint runs the requested checkpoint mode.
//
// The safe upper bound mxSafeFrame is the minimum boundary of all occupied
// aReadMark slots. Frames already copied back are skipped.
//
// PASSIVE copies up to mxSafeFrame and always returns the real progress.
// FULL/RESTART/TRUNCATE require every frame to be copyable; when a reader
// blocks the tail they copy the safe prefix and return ErrCheckpointBusy with
// Busy set. RESTART and TRUNCATE additionally rotate salt1 (incremented) and
// salt2 (randomized), reset the write cursor and cumulative checksum;
// TRUNCATE also truncates the WAL file to 0 bytes.
func (w *WAL) Checkpoint(mode CheckpointMode) (*CheckpointResult, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.closed {
		return nil, ErrClosed
	}

	mxSafe := w.mxSafeFrameLocked()
	target := w.mxFrame
	if mxSafe < target {
		target = mxSafe
	}

	res := &CheckpointResult{
		Mode:        mode,
		MxFrame:     w.mxFrame,
		MxSafeFrame: mxSafe,
	}

	// Copy each not-yet-checkpointed frame up to the safe bound.
	for frameNo := w.checkpointed + 1; frameNo <= target; frameNo++ {
		rec := &w.frames[frameNo-1]
		if err := w.db.WritePage(rec.pgno, rec.page); err != nil {
			return nil, err
		}
		// A commit frame fixes the post-commit database page count.
		if rec.dbSize > 0 {
			if err := w.db.SetPageCount(rec.dbSize); err != nil {
				return nil, err
			}
		}
		w.checkpointed = frameNo
		res.Checkpointed++
	}
	res.TotalCheckpointed = w.checkpointed

	// PASSIVE never waits: report whatever progress was possible.
	if mode == Passive {
		return res, nil
	}

	// FULL/RESTART/TRUNCATE demand that the whole WAL was copyable.
	if w.checkpointed < w.mxFrame {
		res.Busy = true
		return res, ErrCheckpointBusy
	}

	if mode == Restart || mode == Truncate {
		if err := w.restartLocked(mode == Truncate); err != nil {
			return nil, err
		}
		res.Restarted = true
		res.Truncated = mode == Truncate
	}
	return res, nil
}

// restartLocked rotates the WAL generation: salt1 increments, salt2 is
// regenerated, the checkpoint sequence number advances and the write cursor
// returns to frame 0. With truncate the file is additionally cut to 0 bytes;
// otherwise a fresh 32-byte header is written over the old one.
func (w *WAL) restartLocked(truncate bool) error {
	// All frames are in the main database; the in-WAL index can be dropped.
	w.frames = nil
	w.history = make(map[uint32][]uint32)
	w.mxFrame = 0
	w.commitFrame = 0
	w.checkpointed = 0
	for i := range w.slots {
		w.slots[i] = readSlot{}
	}
	w.epoch++

	if truncate {
		if err := w.f.Truncate(0); err != nil {
			return err
		}
		w.headerWritten = false
		// Initialize the next-generation header lazily on first Append, but
		// rotate salts now so callers observing Header() see the new epoch.
		h := w.hdr
		h.CheckpointSeq++
		h.Salt1++
		if err := randomSalt2(&h); err != nil {
			return err
		}
		h.Checksum1, h.Checksum2 = ChecksumHeader(&h)
		w.hdr = h
		w.s0, w.s1 = h.Checksum1, h.Checksum2
		return nil
	}

	h := w.hdr
	h.CheckpointSeq++
	h.Salt1++
	if err := randomSalt2(&h); err != nil {
		return err
	}
	h.Checksum1, h.Checksum2 = ChecksumHeader(&h)
	if err := w.writeHeaderLocked(&h); err != nil {
		return err
	}
	w.hdr = h
	w.s0, w.s1 = h.Checksum1, h.Checksum2
	return nil
}
