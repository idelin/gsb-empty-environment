package saga

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sync"
)

// Journal is the durable write-ahead log used by the engine. Append must make
// the record durable before returning. Load must return only complete records
// and must tolerate the torn final record produced by a crash during append.
type Journal interface {
	Append(ctx context.Context, record Record) error
	Load(ctx context.Context, sagaID string) ([]Record, error)
}

// FileJournal stores one append-only file per saga run. Every Append is
// serialized, written with a trailing newline, and fsynced before it returns.
// Saga IDs are hashed into file names so arbitrary run IDs are safe to use.
type FileJournal struct {
	dir string
	mu  sync.Mutex
}

// NewFileJournal creates the directory if necessary and returns a durable
// journal rooted at dir.
func NewFileJournal(dir string) (*FileJournal, error) {
	if dir == "" {
		return nil, errors.New("saga: journal directory is empty")
	}
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return nil, fmt.Errorf("saga: create journal directory: %w", err)
	}
	return &FileJournal{dir: dir}, nil
}

func (j *FileJournal) path(sagaID string) string {
	sum := sha256.Sum256([]byte(sagaID))
	return filepath.Join(j.dir, hex.EncodeToString(sum[:])+".wal")
}

// Append implements Journal.
func (j *FileJournal) Append(ctx context.Context, record Record) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	line, err := json.Marshal(record)
	if err != nil {
		return fmt.Errorf("saga: marshal journal record: %w", err)
	}
	line = append(line, '\n')

	j.mu.Lock()
	defer j.mu.Unlock()

	path := j.path(record.SagaID)
	_, statErr := os.Stat(path)
	created := errors.Is(statErr, os.ErrNotExist)
	if err := repairTornTail(path); err != nil {
		return err
	}
	f, err := os.OpenFile(path, os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0o600)
	if err != nil {
		return fmt.Errorf("saga: open journal: %w", err)
	}
	if err := writeAll(f, line); err != nil {
		_ = f.Close()
		return fmt.Errorf("saga: append journal: %w", err)
	}
	if err := f.Sync(); err != nil {
		_ = f.Close()
		return fmt.Errorf("saga: sync journal: %w", err)
	}
	if err := f.Close(); err != nil {
		return fmt.Errorf("saga: close journal: %w", err)
	}
	if created {
		if err := syncDirectory(j.dir); err != nil {
			return err
		}
	}
	return nil
}

// repairTornTail truncates an incomplete final line left by a crash so the
// next append starts on a clean JSON-lines boundary.
func repairTornTail(path string) error {
	info, err := os.Stat(path)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return fmt.Errorf("saga: stat journal: %w", err)
	}
	if info.Size() == 0 {
		return nil
	}
	f, err := os.OpenFile(path, os.O_RDWR, 0o600)
	if err != nil {
		return fmt.Errorf("saga: open journal for repair: %w", err)
	}
	defer f.Close()

	var last [1]byte
	if _, err := f.ReadAt(last[:], info.Size()-1); err != nil {
		return fmt.Errorf("saga: read journal tail: %w", err)
	}
	if last[0] == '\n' {
		return nil
	}

	const chunkSize = 4096
	offset := info.Size()
	buf := make([]byte, chunkSize)
	for offset > 0 {
		start := offset - chunkSize
		if start < 0 {
			start = 0
		}
		n := int(offset - start)
		if _, err := f.ReadAt(buf[:n], start); err != nil {
			return fmt.Errorf("saga: scan journal tail: %w", err)
		}
		for i := n - 1; i >= 0; i-- {
			if buf[i] == '\n' {
				if err := f.Truncate(start + int64(i) + 1); err != nil {
					return fmt.Errorf("saga: truncate torn journal tail: %w", err)
				}
				if err := f.Sync(); err != nil {
					return fmt.Errorf("saga: sync repaired journal: %w", err)
				}
				return nil
			}
		}
		offset = start
	}
	if err := f.Truncate(0); err != nil {
		return fmt.Errorf("saga: truncate torn journal: %w", err)
	}
	if err := f.Sync(); err != nil {
		return fmt.Errorf("saga: sync repaired journal: %w", err)
	}
	return nil
}

func syncDirectory(dir string) error {
	f, err := os.Open(dir)
	if err != nil {
		return fmt.Errorf("saga: open journal directory: %w", err)
	}
	defer f.Close()
	if err := f.Sync(); err != nil {
		return fmt.Errorf("saga: sync journal directory: %w", err)
	}
	return nil
}

func writeAll(f *os.File, data []byte) error {
	for len(data) > 0 {
		n, err := f.Write(data)
		if err != nil {
			return err
		}
		if n == 0 {
			return io.ErrShortWrite
		}
		data = data[n:]
	}
	return nil
}

// Load implements Journal. A final record without a terminating newline is
// treated as torn and ignored; all earlier records remain readable.
func (j *FileJournal) Load(ctx context.Context, sagaID string) ([]Record, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	j.mu.Lock()
	defer j.mu.Unlock()

	data, err := os.ReadFile(j.path(sagaID))
	if errors.Is(err, os.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, fmt.Errorf("saga: read journal: %w", err)
	}
	lastNewline := -1
	for i := len(data) - 1; i >= 0; i-- {
		if data[i] == '\n' {
			lastNewline = i
			break
		}
	}
	if lastNewline < 0 {
		return nil, nil
	}
	data = data[:lastNewline+1]

	lines := splitLines(data)
	records := make([]Record, 0, len(lines))
	for i, line := range lines {
		if len(line) == 0 {
			continue
		}
		var record Record
		if err := json.Unmarshal(line, &record); err != nil {
			return nil, fmt.Errorf("saga: decode journal record %d: %w", i+1, err)
		}
		records = append(records, record)
	}
	return records, nil
}

func splitLines(data []byte) [][]byte {
	lines := make([][]byte, 0)
	start := 0
	for i, b := range data {
		if b == '\n' {
			lines = append(lines, data[start:i])
			start = i + 1
		}
	}
	return lines
}

// MemoryJournal is a non-durable Journal useful for unit tests and examples.
// FileJournal should be used whenever process crash recovery matters.
type MemoryJournal struct {
	mu      sync.Mutex
	records map[string][]Record
}

// NewMemoryJournal creates an empty in-memory journal.
func NewMemoryJournal() *MemoryJournal {
	return &MemoryJournal{records: make(map[string][]Record)}
}

// Append implements Journal.
func (j *MemoryJournal) Append(ctx context.Context, record Record) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	j.mu.Lock()
	defer j.mu.Unlock()
	if j.records == nil {
		j.records = make(map[string][]Record)
	}
	j.records[record.SagaID] = append(j.records[record.SagaID], record)
	return nil
}

// Load implements Journal.
func (j *MemoryJournal) Load(ctx context.Context, sagaID string) ([]Record, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	j.mu.Lock()
	defer j.mu.Unlock()
	return append([]Record(nil), j.records[sagaID]...), nil
}
