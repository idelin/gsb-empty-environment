package reorderbuffer

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"fmt"
	"hash/crc32"
	"io"
	"os"
	"path/filepath"
	"sync"
	"sync/atomic"
)

// record is the internal representation kept in memory and in spill blocks.
// seq is a global ingestion sequence number used as a deterministic tie-breaker
// when two changes share an LSN.
type record struct {
	seq    uint64
	change Change
}

// spillSegment describes one immutable spill block.  A transaction can own
// several segments: every time it is selected for spilling, its current
// in-memory chunk becomes one segment.
type spillSegment struct {
	id    string
	count int
	bytes int64
}

// SpillWriter is an append-only block being produced by a SpillStore.
type SpillWriter interface {
	io.Writer
	ID() string
	// Close finalises the block.  It does not delete it.
	Close() error
}

// SpillStore is the injectable temporary block storage used for spill-to-disk.
// Implementations must be safe for concurrent use if a caller shares them.
type SpillStore interface {
	Create() (SpillWriter, error)
	Open(id string) (io.ReadCloser, error)
	Delete(id string) error
}

// MemorySpillStore is an in-memory SpillStore.  It is useful for tests and for
// embedding when the caller already has a bounded block storage abstraction.
// It does not reduce process memory; use FileSpillStore for real spill-to-disk.
type MemorySpillStore struct {
	mu        sync.Mutex
	blocks    map[string][]byte
	nextID    uint64
	liveBytes int64
	closed    bool
}

// NewMemorySpillStore creates an empty in-memory block store.
func NewMemorySpillStore() *MemorySpillStore {
	return &MemorySpillStore{blocks: make(map[string][]byte)}
}

func (s *MemorySpillStore) Create() (SpillWriter, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return nil, ErrClosed
	}
	s.nextID++
	id := fmt.Sprintf("mem-%d", s.nextID)
	return &memorySpillWriter{store: s, id: id}, nil
}

func (s *MemorySpillStore) Open(id string) (io.ReadCloser, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	data, ok := s.blocks[id]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrSpillBlockNotFound, id)
	}
	return io.NopCloser(bytes.NewReader(data)), nil
}

func (s *MemorySpillStore) Delete(id string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	data, ok := s.blocks[id]
	if !ok {
		return nil
	}
	delete(s.blocks, id)
	s.liveBytes -= int64(len(data))
	return nil
}

// Blocks reports the number of live blocks and their total payload bytes.
func (s *MemorySpillStore) Blocks() (count int, bytes int64) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.blocks), s.liveBytes
}

// Close deletes all blocks.
func (s *MemorySpillStore) Close() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.blocks = make(map[string][]byte)
	s.liveBytes = 0
	s.closed = true
	return nil
}

type memorySpillWriter struct {
	store  *MemorySpillStore
	id     string
	buf    bytes.Buffer
	closed bool
}

func (w *memorySpillWriter) Write(p []byte) (int, error) {
	if w.closed {
		return 0, ErrClosed
	}
	return w.buf.Write(p)
}

func (w *memorySpillWriter) ID() string { return w.id }

func (w *memorySpillWriter) Close() error {
	if w.closed {
		return nil
	}
	w.closed = true
	data := append([]byte(nil), w.buf.Bytes()...)

	w.store.mu.Lock()
	defer w.store.mu.Unlock()
	if w.store.closed {
		return ErrClosed
	}
	w.store.blocks[w.id] = data
	w.store.liveBytes += int64(len(data))
	return nil
}

// FileSpillStore stores each spill block in a separate file.  When dir is
// empty, NewFileSpillStore creates a private temporary directory using
// os.MkdirTemp, which honours TMPDIR.
type FileSpillStore struct {
	dir     string
	ownDir  bool
	mu      sync.Mutex
	created map[string]struct{}
	closed  bool
}

var fileBlockSeq atomic.Uint64

// NewFileSpillStore creates a file-backed spill store rooted at dir.  Pass an
// empty dir to create an owned temporary directory.
func NewFileSpillStore(dir string) (*FileSpillStore, error) {
	own := false
	if dir == "" {
		var err error
		dir, err = os.MkdirTemp("", "reorderbuffer-spill-")
		if err != nil {
			return nil, fmt.Errorf("reorderbuffer: create spill dir: %w", err)
		}
		own = true
	} else if err := os.MkdirAll(dir, 0o700); err != nil {
		return nil, fmt.Errorf("reorderbuffer: create spill dir: %w", err)
	}
	return &FileSpillStore{
		dir:     dir,
		ownDir:  own,
		created: make(map[string]struct{}),
	}, nil
}

func (s *FileSpillStore) Create() (SpillWriter, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return nil, ErrClosed
	}
	id := fmt.Sprintf("blk-%d-%d", os.Getpid(), fileBlockSeq.Add(1))
	path := filepath.Join(s.dir, id)
	f, err := os.OpenFile(path, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0o600)
	if err != nil {
		return nil, fmt.Errorf("reorderbuffer: create spill block: %w", err)
	}
	s.created[id] = struct{}{}
	return &fileSpillWriter{store: s, id: id, file: f}, nil
}

func (s *FileSpillStore) Open(id string) (io.ReadCloser, error) {
	if filepath.Base(id) != id || id == "." || id == "" {
		return nil, fmt.Errorf("%w: invalid id %q", ErrSpillBlockNotFound, id)
	}
	s.mu.Lock()
	_, ok := s.created[id]
	s.mu.Unlock()
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrSpillBlockNotFound, id)
	}
	f, err := os.Open(filepath.Join(s.dir, id))
	if err != nil {
		if os.IsNotExist(err) {
			return nil, fmt.Errorf("%w: %s", ErrSpillBlockNotFound, id)
		}
		return nil, err
	}
	return f, nil
}

func (s *FileSpillStore) Delete(id string) error {
	if filepath.Base(id) != id || id == "." || id == "" {
		return nil
	}
	err := os.Remove(filepath.Join(s.dir, id))
	if err != nil && !os.IsNotExist(err) {
		return err
	}
	s.mu.Lock()
	delete(s.created, id)
	s.mu.Unlock()
	return nil
}

// Close deletes every block created by this store.  A store created with an
// empty dir also removes that directory.
func (s *FileSpillStore) Close() error {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return nil
	}
	s.closed = true
	ids := make([]string, 0, len(s.created))
	for id := range s.created {
		ids = append(ids, id)
	}
	s.created = make(map[string]struct{})
	dir, own := s.dir, s.ownDir
	s.mu.Unlock()

	var firstErr error
	for _, id := range ids {
		if err := os.Remove(filepath.Join(dir, id)); err != nil && !os.IsNotExist(err) && firstErr == nil {
			firstErr = err
		}
	}
	if own {
		if err := os.RemoveAll(dir); err != nil && firstErr == nil {
			firstErr = err
		}
	}
	return firstErr
}

type fileSpillWriter struct {
	store  *FileSpillStore
	id     string
	file   *os.File
	closed bool
}

func (w *fileSpillWriter) Write(p []byte) (int, error) {
	if w.closed {
		return 0, ErrClosed
	}
	return w.file.Write(p)
}

func (w *fileSpillWriter) ID() string { return w.id }

func (w *fileSpillWriter) Close() error {
	if w.closed {
		return nil
	}
	w.closed = true
	return w.file.Close()
}

const (
	spillMagic       = "RB01"
	spillHeaderBytes = 4 + 2 + 4
	spillRecordMax   = 1 << 30
)

// writeSpillBlock serialises records into a new immutable block.  The caller
// must pass records sorted by (LSN, seq).
func writeSpillBlock(store SpillStore, records []record) (spillSegment, error) {
	seg := spillSegment{count: len(records)}
	if len(records) == 0 {
		return seg, nil
	}

	sw, err := store.Create()
	if err != nil {
		return seg, err
	}
	seg.id = sw.ID()

	bw := bufio.NewWriterSize(sw, 32*1024)
	written := int64(0)
	fail := func(cause error) (spillSegment, error) {
		_ = sw.Close()
		_ = store.Delete(seg.id)
		return spillSegment{}, cause
	}

	header := make([]byte, spillHeaderBytes)
	copy(header[0:4], spillMagic)
	binary.LittleEndian.PutUint16(header[4:6], 1)
	binary.LittleEndian.PutUint32(header[6:10], uint32(len(records)))
	if _, err := bw.Write(header); err != nil {
		return fail(err)
	}
	written += int64(len(header))

	var scratch []byte
	for _, rec := range records {
		body, err := encodeRecordBody(rec)
		if err != nil {
			return fail(err)
		}
		if len(body) > spillRecordMax {
			return fail(fmt.Errorf("%w: record too large", ErrSpillCorrupt))
		}
		if cap(scratch) < 8+len(body) {
			scratch = make([]byte, 8+len(body))
		} else {
			scratch = scratch[:8+len(body)]
		}
		binary.LittleEndian.PutUint32(scratch[0:4], uint32(len(body)))
		binary.LittleEndian.PutUint32(scratch[4:8], crc32.ChecksumIEEE(body))
		copy(scratch[8:], body)
		if _, err := bw.Write(scratch); err != nil {
			return fail(err)
		}
		written += int64(len(scratch))
	}
	if err := bw.Flush(); err != nil {
		return fail(err)
	}
	if err := sw.Close(); err != nil {
		_ = store.Delete(seg.id)
		return spillSegment{}, err
	}
	seg.bytes = written
	return seg, nil
}

func encodeRecordBody(rec record) ([]byte, error) {
	c := rec.change
	oldLen := len(c.OldTuple)
	newLen := len(c.NewTuple)
	bodyLen := 8 + 8 + 4 + 4 + 1 + 4 + 4 + oldLen + newLen
	if oldLen > spillRecordMax || newLen > spillRecordMax || bodyLen > spillRecordMax {
		return nil, fmt.Errorf("%w: record too large", ErrSpillCorrupt)
	}
	body := make([]byte, bodyLen)
	binary.LittleEndian.PutUint64(body[0:8], rec.seq)
	binary.LittleEndian.PutUint64(body[8:16], uint64(c.LSN))
	binary.LittleEndian.PutUint32(body[16:20], uint32(c.XID))
	binary.LittleEndian.PutUint32(body[20:24], c.RelationID)
	body[24] = byte(c.Kind)
	binary.LittleEndian.PutUint32(body[25:29], uint32(oldLen))
	binary.LittleEndian.PutUint32(body[29:33], uint32(newLen))
	copy(body[33:33+oldLen], c.OldTuple)
	copy(body[33+oldLen:], c.NewTuple)
	return body, nil
}

func decodeRecordBody(body []byte) (record, error) {
	if len(body) < 33 {
		return record{}, fmt.Errorf("%w: short record", ErrSpillCorrupt)
	}
	seq := binary.LittleEndian.Uint64(body[0:8])
	lsn := LSN(binary.LittleEndian.Uint64(body[8:16]))
	xid := XID(binary.LittleEndian.Uint32(body[16:20]))
	rel := binary.LittleEndian.Uint32(body[20:24])
	kind := ChangeKind(body[24])
	oldLen := int(binary.LittleEndian.Uint32(body[25:29]))
	newLen := int(binary.LittleEndian.Uint32(body[29:33]))
	if oldLen < 0 || newLen < 0 || oldLen > len(body)-33 || newLen > len(body)-33-oldLen {
		return record{}, fmt.Errorf("%w: invalid tuple length", ErrSpillCorrupt)
	}
	if oldLen+newLen != len(body)-33 {
		return record{}, fmt.Errorf("%w: trailing tuple bytes", ErrSpillCorrupt)
	}
	ch := Change{
		XID:        xid,
		LSN:        lsn,
		Kind:       kind,
		RelationID: rel,
		OldTuple:   cloneBytes(body[33 : 33+oldLen]),
		NewTuple:   cloneBytes(body[33+oldLen:]),
	}
	if err := ch.validate(); err != nil {
		return record{}, fmt.Errorf("%w: %v", ErrSpillCorrupt, err)
	}
	return record{seq: seq, change: ch}, nil
}

type spillRecordIterator struct {
	rc        io.ReadCloser
	br        *bufio.Reader
	remaining int
	closed    bool
}

func newSpillRecordIterator(store SpillStore, seg spillSegment) (*spillRecordIterator, error) {
	rc, err := store.Open(seg.id)
	if err != nil {
		return nil, err
	}
	it := &spillRecordIterator{
		rc:        rc,
		br:        bufio.NewReaderSize(rc, 32*1024),
		remaining: seg.count,
	}
	header := make([]byte, spillHeaderBytes)
	if _, err := io.ReadFull(it.br, header); err != nil {
		_ = it.Close()
		return nil, fmt.Errorf("%w: %v", ErrSpillCorrupt, err)
	}
	if string(header[0:4]) != spillMagic {
		_ = it.Close()
		return nil, fmt.Errorf("%w: bad magic", ErrSpillCorrupt)
	}
	if version := binary.LittleEndian.Uint16(header[4:6]); version != 1 {
		_ = it.Close()
		return nil, fmt.Errorf("%w: unsupported version %d", ErrSpillCorrupt, version)
	}
	count := int(binary.LittleEndian.Uint32(header[6:10]))
	if count != seg.count {
		_ = it.Close()
		return nil, fmt.Errorf("%w: count mismatch: header=%d segment=%d", ErrSpillCorrupt, count, seg.count)
	}
	return it, nil
}

func (it *spillRecordIterator) Next() (record, bool, error) {
	if it.closed || it.remaining == 0 {
		if !it.closed {
			_ = it.Close()
		}
		return record{}, false, nil
	}
	var prefix [8]byte
	if _, err := io.ReadFull(it.br, prefix[:]); err != nil {
		_ = it.Close()
		return record{}, false, fmt.Errorf("%w: %v", ErrSpillCorrupt, err)
	}
	bodyLen := int(binary.LittleEndian.Uint32(prefix[0:4]))
	wantCRC := binary.LittleEndian.Uint32(prefix[4:8])
	if bodyLen < 33 || bodyLen > spillRecordMax {
		return record{}, false, fmt.Errorf("%w: invalid body length %d", ErrSpillCorrupt, bodyLen)
	}
	body := make([]byte, bodyLen)
	if _, err := io.ReadFull(it.br, body); err != nil {
		_ = it.Close()
		return record{}, false, fmt.Errorf("%w: %v", ErrSpillCorrupt, err)
	}
	if got := crc32.ChecksumIEEE(body); got != wantCRC {
		_ = it.Close()
		return record{}, false, fmt.Errorf("%w: checksum mismatch", ErrSpillCorrupt)
	}
	rec, err := decodeRecordBody(body)
	if err != nil {
		_ = it.Close()
		return record{}, false, err
	}
	it.remaining--
	if it.remaining == 0 {
		_ = it.Close()
	}
	return rec, true, nil
}

func (it *spillRecordIterator) Close() error {
	if it.closed {
		return nil
	}
	it.closed = true
	if it.rc == nil {
		return nil
	}
	return it.rc.Close()
}
