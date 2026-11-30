package wal

import (
	"errors"
	"fmt"
	"io"
	"os"
)

// RecoveryInfo summarizes a recovery pass.
type RecoveryInfo struct {
	Header          Header
	ValidFrames     uint32 // frames passing salt + checksum validation
	CommitFrame     uint32 // last frame with dbSize > 0
	CommittedFrames uint32 // frames retained after uncommitted-tail truncation
	StoppedAt       uint32 // first rejected frame (0 means none)
	StopReason      string
	PageIndex       map[uint32]uint32 // pgno -> latest committed frame
}

type rawFrame struct {
	fh   FrameHeader
	page []byte
}

type replayResult struct {
	header      Header
	valid       []rawFrame
	commitFrame uint32
	stoppedAt   uint32
	reason      string
}

// Recover re-runs crash recovery over the current WAL file and rebuilds the
// in-memory page index. Open invokes the same logic automatically.
//
// Recovery walks frames from frame 1, seeding the cumulative checksum with
// the header checksum. It stops at the first frame whose salts differ from
// the header or whose recomputed checksum breaks the chain, so stale frames
// left by a reused WAL file are never read. Frames after the last commit
// frame (the last non-zero dbSize) are discarded, and only the retained
// prefix builds the pgno -> latestFrame index.
func (w *WAL) Recover() (*RecoveryInfo, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.closed {
		return nil, ErrClosed
	}
	return w.replayLocked()
}

// RecoverFile runs read-only recovery against a WAL path without taking a
// write lock on an existing WAL handle.
func RecoverFile(path string) (*RecoveryInfo, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()

	st, err := f.Stat()
	if err != nil {
		return nil, err
	}
	res, err := replayReaderAt(f, st.Size())
	if err != nil {
		return nil, err
	}
	return buildRecoveryInfo(res), nil
}

func (w *WAL) replayLocked() (*RecoveryInfo, error) {
	st, err := w.f.Stat()
	if err != nil {
		return nil, err
	}
	res, err := replayReaderAt(w.f, st.Size())
	if err != nil {
		return nil, err
	}

	retained := res.retained()
	index := make(map[uint32]uint32, len(retained))
	history := make(map[uint32][]uint32, len(retained))
	records := make([]frameRecord, 0, len(retained))
	for i, rf := range retained {
		frameNo := uint32(i + 1)
		index[rf.fh.PageNo] = frameNo
		history[rf.fh.PageNo] = append(history[rf.fh.PageNo], frameNo)
		records = append(records, frameRecord{
			frame:  frameNo,
			pgno:   rf.fh.PageNo,
			dbSize: rf.fh.DBSize,
			page:   rf.page,
		})
	}

	// After dropping an uncommitted tail, the running checksum continues from
	// the last retained frame (or the header sum when nothing remains).
	next0, next1 := res.header.Checksum1, res.header.Checksum2
	if len(retained) > 0 {
		last := retained[len(retained)-1].fh
		next0, next1 = last.Checksum1, last.Checksum2
	}

	// The write cursor points at the last retained frame so later appends
	// overwrite any stale on-disk tail.
	w.hdr = res.header
	w.little = littleChecksum(res.header.Magic)
	w.pageSize = res.header.PageSize
	w.frameSize = FrameHdrSize + res.header.PageSize
	w.frames = records
	w.history = history
	w.mxFrame = uint32(len(records))
	w.commitFrame = res.commitFrame
	w.checkpointed = 0
	w.s0, w.s1 = next0, next1
	w.headerWritten = true

	info := buildRecoveryInfo(res)
	info.PageIndex = index
	return info, nil
}

// retained returns the frame prefix up to and including the last commit
// frame; it is nil when no commit frame exists.
func (r *replayResult) retained() []rawFrame {
	if r.commitFrame == 0 {
		return nil
	}
	if int(r.commitFrame) < len(r.valid) {
		return r.valid[:r.commitFrame]
	}
	return r.valid
}

func buildRecoveryInfo(r *replayResult) *RecoveryInfo {
	retained := r.retained()
	index := make(map[uint32]uint32, len(retained))
	for i, rf := range retained {
		index[rf.fh.PageNo] = uint32(i + 1)
	}
	return &RecoveryInfo{
		Header:          r.header,
		ValidFrames:     uint32(len(r.valid)),
		CommitFrame:     r.commitFrame,
		CommittedFrames: uint32(len(retained)),
		StoppedAt:       r.stoppedAt,
		StopReason:      r.reason,
		PageIndex:       index,
	}
}

// replayReaderAt implements the shared validation loop used by both an open
// WAL handle and the standalone RecoverFile entry point.
func replayReaderAt(ra io.ReaderAt, size int64) (*replayResult, error) {
	hdrBuf := make([]byte, HeaderSize)
	if _, err := ra.ReadAt(hdrBuf, 0); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrBadHeader, err)
	}
	var h Header
	if err := h.UnmarshalBinary(hdrBuf); err != nil {
		return nil, err
	}
	want0, want1 := ChecksumHeader(&h)
	if h.Checksum1 != want0 || h.Checksum2 != want1 {
		return nil, fmt.Errorf("%w: header checksum mismatch", ErrBadHeader)
	}

	little := littleChecksum(h.Magic)
	frameSize := FrameHdrSize + h.PageSize
	maxFrames := uint32((size - HeaderSize) / int64(frameSize))

	res := &replayResult{header: h}
	s0, s1 := h.Checksum1, h.Checksum2
	chunk := make([]byte, frameSize)

	for frameNo := uint32(1); frameNo <= maxFrames; frameNo++ {
		off := int64(HeaderSize) + int64(frameNo-1)*int64(frameSize)
		n, readErr := ra.ReadAt(chunk, off)
		if uint32(n) < frameSize {
			res.stoppedAt = frameNo
			res.reason = "short frame"
			if readErr != nil && !errors.Is(readErr, io.EOF) {
				return nil, readErr
			}
			break
		}
		var fh FrameHeader
		if err := fh.UnmarshalBinary(chunk[:FrameHdrSize]); err != nil {
			res.stoppedAt = frameNo
			res.reason = err.Error()
			break
		}
		page := chunk[FrameHdrSize:]

		if fh.Salt1 != h.Salt1 || fh.Salt2 != h.Salt2 {
			res.stoppedAt = frameNo
			res.reason = "salt mismatch"
			break
		}
		got0, got1 := frameChecksum(little, &fh, page, s0, s1)
		if got0 != fh.Checksum1 || got1 != fh.Checksum2 {
			res.stoppedAt = frameNo
			res.reason = "checksum mismatch"
			break
		}
		s0, s1 = got0, got1
		res.valid = append(res.valid, rawFrame{fh: fh, page: append([]byte(nil), page...)})
		if fh.DBSize > 0 {
			res.commitFrame = frameNo
		}
	}
	return res, nil
}
