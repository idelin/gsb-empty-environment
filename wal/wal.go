package wal

import (
	"crypto/rand"
	"errors"
	"fmt"
	"os"
	"sync"
)

var (
	// ErrNoReadMark is returned when all aReadMark slots are occupied.
	ErrNoReadMark = errors.New("wal: no free read-mark slot")
	// ErrCheckpointBusy is returned by FULL/RESTART/TRUNCATE when an active
	// reader prevents all frames from being checkpointed.
	ErrCheckpointBusy = errors.New("wal: checkpoint blocked by active reader")
	// ErrSnapshotStale is returned when a snapshot can no longer be served
	// because the WAL was restarted or truncated after it began.
	ErrSnapshotStale = errors.New("wal: snapshot invalidated by WAL restart")
	// ErrClosed is returned when the WAL has already been closed.
	ErrClosed = errors.New("wal: closed")
)

// frameRecord retains one validated WAL frame in memory for snapshot reads.
type frameRecord struct {
	frame  uint32
	pgno   uint32
	dbSize uint32
	page   []byte
}

// readSlot is one aReadMark entry; refcount 0 means the slot is free.
type readSlot struct {
	mxFrame  uint32
	refcount int
}

// WAL is an append-only prewrite log over a main database BlockStore.
type WAL struct {
	mu sync.Mutex

	path string
	f    *os.File
	db   BlockStore

	hdr       Header
	little    bool
	pageSize  uint32
	frameSize uint32

	// frames holds every valid frame in frame order (index 0 == frame 1).
	frames []frameRecord
	// history maps pgno to frame numbers touching that page, ascending.
	history map[uint32][]uint32

	// mxFrame is the last valid frame; commitFrame is the last commit frame.
	mxFrame      uint32
	commitFrame  uint32
	checkpointed uint32 // frames already copied back to the main database

	// running (s0, s1) after mxFrame, seeds the next appended frame.
	s0, s1 uint32

	slots [ReadMarkCount]readSlot

	// headerWritten is false only while a truncated WAL still has no header.
	headerWritten bool
	closed        bool
	// epoch invalidates snapshots taken before a WAL restart/truncate.
	epoch uint64
}

// Option configures Open.
type Option func(*openConfig)

type openConfig struct {
	pageSize uint32
	magic    uint32
}

// WithPageSize sets the page size used when creating a new WAL.
func WithPageSize(n uint32) Option {
	return func(c *openConfig) { c.pageSize = n }
}

// WithMagic selects the checksum byte order for a newly created WAL:
// WALMagicLE (0x377f0682) or WALMagicBE (0x377f0683).
func WithMagic(magic uint32) Option {
	return func(c *openConfig) { c.magic = magic }
}

// Open opens the WAL at path (creating it if absent) and immediately runs
// crash recovery. An existing file is never truncated; stale frames from a
// previous WAL generation are simply ignored during recovery.
func Open(path string, db BlockStore, opts ...Option) (*WAL, error) {
	cfg := openConfig{pageSize: 4096, magic: WALMagicBE}
	for _, opt := range opts {
		opt(&cfg)
	}
	if !validPageSize(cfg.pageSize) {
		return nil, fmt.Errorf("%w: %d", ErrBadPageSize, cfg.pageSize)
	}
	if cfg.magic != WALMagicLE && cfg.magic != WALMagicBE {
		return nil, fmt.Errorf("%w: unknown magic 0x%08x", ErrBadHeader, cfg.magic)
	}

	f, err := os.OpenFile(path, os.O_RDWR|os.O_CREATE, 0o644)
	if err != nil {
		return nil, err
	}

	w := &WAL{
		path:    path,
		f:       f,
		db:      db,
		history: make(map[uint32][]uint32),
	}

	st, err := f.Stat()
	if err != nil {
		f.Close()
		return nil, err
	}
	if st.Size() == 0 {
		if err := w.initNewHeader(cfg.pageSize, cfg.magic); err != nil {
			f.Close()
			return nil, err
		}
		return w, nil
	}

	if _, err := w.replayLocked(); err != nil {
		f.Close()
		return nil, err
	}
	return w, nil
}

// Close releases the WAL file descriptor.
func (w *WAL) Close() error {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.closed {
		return ErrClosed
	}
	w.closed = true
	return w.f.Close()
}

func (w *WAL) initNewHeader(pageSize, magic uint32) error {
	h := Header{
		Magic:    magic,
		Version:  WALHeaderVersion,
		PageSize: pageSize,
	}
	if err := randomSalts(&h); err != nil {
		return err
	}
	h.Checksum1, h.Checksum2 = ChecksumHeader(&h)
	if err := w.writeHeaderLocked(&h); err != nil {
		return err
	}
	w.hdr = h
	w.little = littleChecksum(h.Magic)
	w.pageSize = h.PageSize
	w.frameSize = FrameHdrSize + h.PageSize
	w.s0, w.s1 = h.Checksum1, h.Checksum2
	return nil
}

// randomSalt2 regenerates only salt-2; salt-1 is a monotonic generation
// counter and must be preserved (and incremented separately) on restart.
func randomSalt2(h *Header) error {
	var b [4]byte
	if _, err := rand.Read(b[:]); err != nil {
		return err
	}
	h.Salt2 = uint32(b[0])<<24 | uint32(b[1])<<16 | uint32(b[2])<<8 | uint32(b[3])
	return nil
}

// randomSalts picks two fresh random salts for a brand-new WAL header.
func randomSalts(h *Header) error {
	var b [8]byte
	if _, err := rand.Read(b[:]); err != nil {
		return err
	}
	h.Salt1 = uint32(b[0])<<24 | uint32(b[1])<<16 | uint32(b[2])<<8 | uint32(b[3])
	h.Salt2 = uint32(b[4])<<24 | uint32(b[5])<<16 | uint32(b[6])<<8 | uint32(b[7])
	return nil
}

// writeHeaderLocked serializes and persists h at offset 0.
func (w *WAL) writeHeaderLocked(h *Header) error {
	buf, err := h.MarshalBinary()
	if err != nil {
		return err
	}
	if _, err := w.f.WriteAt(buf, 0); err != nil {
		return err
	}
	if err := w.f.Sync(); err != nil {
		return err
	}
	w.headerWritten = true
	return nil
}

// Append writes one frame containing page for pgno. dbSize > 0 marks a commit
// frame that establishes the new database size; dbSize == 0 marks a frame
// inside an open transaction. The frame is checksummed with the running
// cumulative (s0, s1) and appended after the current mxFrame.
func (w *WAL) Append(pgno uint32, dbSize uint32, page []byte) (frameNo uint32, err error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.closed {
		return 0, ErrClosed
	}
	if pgno == 0 {
		return 0, errors.New("wal: page number 0 is reserved")
	}
	if uint32(len(page)) != w.pageSize {
		return 0, fmt.Errorf("wal: page length %d, want %d", len(page), w.pageSize)
	}
	if !w.headerWritten {
		if err := w.initNewHeader(w.pageSize, w.hdr.Magic); err != nil {
			return 0, err
		}
	}

	fh := FrameHeader{
		PageNo: pgno,
		DBSize: dbSize,
		Salt1:  w.hdr.Salt1,
		Salt2:  w.hdr.Salt2,
	}
	// The cumulative chain always continues from the previous frame's
	// checksum; for the first frame that seed is the WAL header checksum.
	s0, s1 := frameChecksum(w.little, &fh, page, w.s0, w.s1)
	fh.Checksum1, fh.Checksum2 = s0, s1

	head, err := fh.MarshalBinary()
	if err != nil {
		return 0, err
	}
	off := int64(HeaderSize) + int64(w.mxFrame)*int64(w.frameSize)
	if _, err := w.f.WriteAt(head, off); err != nil {
		return 0, err
	}
	if _, err := w.f.WriteAt(page, off+FrameHdrSize); err != nil {
		return 0, err
	}
	if err := w.f.Sync(); err != nil {
		return 0, err
	}

	w.mxFrame++
	frameNo = w.mxFrame
	pageCopy := append([]byte(nil), page...)
	w.frames = append(w.frames, frameRecord{
		frame:  frameNo,
		pgno:   pgno,
		dbSize: dbSize,
		page:   pageCopy,
	})
	w.history[pgno] = append(w.history[pgno], frameNo)
	w.s0, w.s1 = s0, s1
	if dbSize > 0 {
		w.commitFrame = frameNo
	}
	return frameNo, nil
}

// MxFrame returns the current last valid frame number.
func (w *WAL) MxFrame() uint32 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.mxFrame
}

// PageSize returns the WAL page size.
func (w *WAL) PageSize() uint32 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.pageSize
}

// Header returns a copy of the current WAL header.
func (w *WAL) Header() Header {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.hdr
}
