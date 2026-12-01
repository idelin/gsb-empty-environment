package rendezvous

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"sync"
)

// ShardStore is the durability boundary for checkpoint shards. The
// coordination package ships an in-memory implementation and an atomic
// filesystem implementation; callers may provide their own (e.g. object
// storage backed) implementation.
type ShardStore interface {
	// WriteShard persists one shard and returns the lowercase hex SHA-256 of
	// the payload.
	WriteShard(ctx context.Context, step int64, rank int, data []byte) (checksum string, err error)
	// ReadShard reads one shard, returning its payload and stored checksum.
	ReadShard(ctx context.Context, step int64, rank int) (data []byte, checksum string, err error)
}

// ChecksumSHA256 returns the lowercase hex SHA-256 digest of data.
func ChecksumSHA256(data []byte) string {
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

// MemoryShardStore is a concurrency-safe in-memory ShardStore used by tests
// and default wiring.
type MemoryShardStore struct {
	mu     sync.RWMutex
	shards map[string][]byte
}

// NewMemoryShardStore creates an empty in-memory store.
func NewMemoryShardStore() *MemoryShardStore {
	return &MemoryShardStore{shards: make(map[string][]byte)}
}

func memoryKey(step int64, rank int) string {
	return fmt.Sprintf("step-%d/shard-%d", step, rank)
}

// WriteShard copies the payload before storing so later caller mutations do
// not affect persisted state.
func (s *MemoryShardStore) WriteShard(_ context.Context, step int64, rank int, data []byte) (string, error) {
	cp := append([]byte(nil), data...)
	s.mu.Lock()
	s.shards[memoryKey(step, rank)] = cp
	s.mu.Unlock()
	return ChecksumSHA256(cp), nil
}

// ReadShard returns a copy of the payload and its checksum.
func (s *MemoryShardStore) ReadShard(_ context.Context, step int64, rank int) ([]byte, string, error) {
	s.mu.RLock()
	data, ok := s.shards[memoryKey(step, rank)]
	s.mu.RUnlock()
	if !ok {
		return nil, "", fmt.Errorf("%w: step=%d rank=%d", ErrShardMissing, step, rank)
	}
	cp := append([]byte(nil), data...)
	return cp, ChecksumSHA256(cp), nil
}

// CorruptShard flips one byte of a persisted shard. It is a fault-injection
// helper for tests simulating silent disk corruption.
func (s *MemoryShardStore) CorruptShard(step int64, rank int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if data, ok := s.shards[memoryKey(step, rank)]; ok && len(data) > 0 {
		data[len(data)/2] ^= 0xFF
	}
}

// FileShardStore persists shards as individual files under root with atomic
// temp-file-plus-rename writes.
type FileShardStore struct {
	root string
}

// NewFileShardStore creates root (and parents) if needed.
func NewFileShardStore(root string) (*FileShardStore, error) {
	if err := os.MkdirAll(root, 0o755); err != nil {
		return nil, fmt.Errorf("rendezvous: create shard store root %q: %w", root, err)
	}
	return &FileShardStore{root: root}, nil
}

func (s *FileShardStore) shardDir(step int64) string {
	return filepath.Join(s.root, fmt.Sprintf("step-%d", step))
}

func (s *FileShardStore) shardPath(step int64, rank int) string {
	return filepath.Join(s.shardDir(step), fmt.Sprintf("shard-%d.bin", rank))
}

// WriteShard writes to a temp file in the destination directory, fsyncs it and
// atomically renames it into place.
func (s *FileShardStore) WriteShard(_ context.Context, step int64, rank int, data []byte) (string, error) {
	dir := s.shardDir(step)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return "", fmt.Errorf("rendezvous: mkdir %q: %w", dir, err)
	}
	final := s.shardPath(step, rank)
	tmp, err := os.CreateTemp(dir, fmt.Sprintf(".shard-%d-*.tmp", rank))
	if err != nil {
		return "", fmt.Errorf("rendezvous: create temp shard: %w", err)
	}
	tmpName := tmp.Name()
	cleanup := func() { _ = os.Remove(tmpName) }
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		cleanup()
		return "", fmt.Errorf("rendezvous: write shard: %w", err)
	}
	if err := tmp.Sync(); err != nil {
		_ = tmp.Close()
		cleanup()
		return "", fmt.Errorf("rendezvous: fsync shard: %w", err)
	}
	if err := tmp.Close(); err != nil {
		cleanup()
		return "", fmt.Errorf("rendezvous: close shard: %w", err)
	}
	if err := os.Rename(tmpName, final); err != nil {
		cleanup()
		return "", fmt.Errorf("rendezvous: rename shard into place: %w", err)
	}
	return ChecksumSHA256(data), nil
}

// ReadShard reads the shard file and recomputes its checksum.
func (s *FileShardStore) ReadShard(_ context.Context, step int64, rank int) ([]byte, string, error) {
	data, err := os.ReadFile(s.shardPath(step, rank))
	if err != nil {
		if os.IsNotExist(err) {
			return nil, "", fmt.Errorf("%w: step=%d rank=%d", ErrShardMissing, step, rank)
		}
		return nil, "", fmt.Errorf("rendezvous: read shard: %w", err)
	}
	return data, ChecksumSHA256(data), nil
}
