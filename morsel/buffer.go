package morsel

import (
	"errors"
	"os"
	"path/filepath"
	"sort"
	"sync"
	"time"
)

// ErrOutOfMemory is returned by Reserve when the budget is exhausted and
// no registered Spillable could free anything further.
var ErrOutOfMemory = errors.New("morsel: memory budget exhausted and nothing left to spill")

// Spillable is an operator (or operator state) that can evict memory to a
// BlockStore on demand. Evict must release at least up to need accounted
// bytes back to the BufferManager (via BufferManager.Release) and return
// the number of bytes actually freed; it returns 0 when nothing further
// can be spilled. Implementations must be safe for concurrent use and
// must not be called while the BufferManager holds its internal lock.
type Spillable interface {
	// SpillPriority orders victims: higher values are evicted first.
	SpillPriority() int
	Evict(need int64) int64
}

// BufferManager is the centralized memory accountant for one query. It
// enforces a hard budget: Reserve either succeeds, frees budget by
// triggering spills, or fails with ErrOutOfMemory.
type BufferManager struct {
	mu        sync.Mutex
	limit     int64
	used      int64
	highWater int64
	seq       int64
	regs      map[int64]Spillable
	// changed is closed and replaced on every Release/Register to wake
	// Reserves that are waiting for spill progress made by other
	// goroutines.
	changed chan struct{}
}

// NewBufferManager creates a manager with the given byte budget.
func NewBufferManager(limitBytes int64) *BufferManager {
	return &BufferManager{limit: limitBytes, regs: make(map[int64]Spillable), changed: make(chan struct{})}
}

// Limit returns the configured budget in bytes.
func (bm *BufferManager) Limit() int64 { return bm.limit }

// Used returns the currently accounted resident bytes.
func (bm *BufferManager) Used() int64 {
	bm.mu.Lock()
	defer bm.mu.Unlock()
	return bm.used
}

// HighWater returns the peak accounted resident bytes; it never exceeds
// Limit, which tests use to prove the hard budget holds.
func (bm *BufferManager) HighWater() int64 {
	bm.mu.Lock()
	defer bm.mu.Unlock()
	return bm.highWater
}

// Register adds a Spillable and returns an idempotent unregister func.
func (bm *BufferManager) Register(s Spillable) (unregister func()) {
	bm.mu.Lock()
	bm.seq++
	id := bm.seq
	bm.regs[id] = s
	close(bm.changed)
	bm.changed = make(chan struct{})
	bm.mu.Unlock()
	var once sync.Once
	return func() {
		once.Do(func() {
			bm.mu.Lock()
			delete(bm.regs, id)
			bm.mu.Unlock()
		})
	}
}

// oomGrace is how long Reserve waits without any spill progress before
// declaring the budget genuinely exhausted. Under concurrency, an Evict
// pass can transiently find every resident partition pinned or already
// being evicted by another worker; waiting for the next Release resolves
// that. A genuine deadlock (budget smaller than the working set pinned
// by all workers) surfaces as ErrOutOfMemory after this grace period
// instead of hanging forever.
const oomGrace = 2 * time.Second

// Reserve accounts n bytes against the budget, spilling registered
// operators (highest priority first) when necessary. It blocks while
// concurrent spills are making progress and only fails with
// ErrOutOfMemory once no progress is possible.
func (bm *BufferManager) Reserve(n int64) error {
	var stagnantSince time.Time
	for {
		bm.mu.Lock()
		if bm.used+n <= bm.limit {
			bm.used += n
			if bm.used > bm.highWater {
				bm.highWater = bm.used
			}
			bm.mu.Unlock()
			return nil
		}
		need := bm.used + n - bm.limit
		victims := make([]Spillable, 0, len(bm.regs))
		for _, s := range bm.regs {
			victims = append(victims, s)
		}
		changed := bm.changed
		bm.mu.Unlock()

		sort.SliceStable(victims, func(i, j int) bool {
			return victims[i].SpillPriority() > victims[j].SpillPriority()
		})
		var freed int64
		for _, s := range victims {
			want := need - freed
			if want <= 0 {
				break
			}
			freed += s.Evict(want)
		}
		if freed == 0 {
			// No progress this round: either transient contention
			// (concurrent spills/pins) or genuine exhaustion. Wait for
			// the next state change before deciding.
			if stagnantSince.IsZero() {
				stagnantSince = time.Now()
			}
			remaining := oomGrace - time.Since(stagnantSince)
			if remaining <= 0 {
				return ErrOutOfMemory
			}
			select {
			case <-changed:
			case <-time.After(remaining):
				return ErrOutOfMemory
			}
		} else {
			stagnantSince = time.Time{}
		}
	}
}

// Release returns n previously reserved bytes to the budget.
func (bm *BufferManager) Release(n int64) {
	bm.mu.Lock()
	bm.used -= n
	if bm.used < 0 {
		bm.used = 0
	}
	close(bm.changed)
	bm.changed = make(chan struct{})
	bm.mu.Unlock()
}

// BlockStore is the injectable virtual block device used for spilled
// partitions. Implementations must be safe for concurrent use.
type BlockStore interface {
	Write(id string, data []byte) error
	Read(id string) ([]byte, error)
	Delete(id string) error
	// LiveBlocks reports the number of blocks currently stored; it must
	// return 0 after a query cleaned up correctly.
	LiveBlocks() int
}

// MemBlockStore is an in-memory BlockStore, convenient for tests and for
// purely logical spill accounting.
type MemBlockStore struct {
	mu     sync.Mutex
	blocks map[string][]byte
}

// NewMemBlockStore creates an empty in-memory store.
func NewMemBlockStore() *MemBlockStore {
	return &MemBlockStore{blocks: make(map[string][]byte)}
}

func (s *MemBlockStore) Write(id string, data []byte) error {
	cp := make([]byte, len(data))
	copy(cp, data)
	s.mu.Lock()
	s.blocks[id] = cp
	s.mu.Unlock()
	return nil
}

func (s *MemBlockStore) Read(id string) ([]byte, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	b, ok := s.blocks[id]
	if !ok {
		return nil, os.ErrNotExist
	}
	cp := make([]byte, len(b))
	copy(cp, b)
	return cp, nil
}

func (s *MemBlockStore) Delete(id string) error {
	s.mu.Lock()
	delete(s.blocks, id)
	s.mu.Unlock()
	return nil
}

func (s *MemBlockStore) LiveBlocks() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.blocks)
}

// FileBlockStore persists blocks as files inside a directory (e.g. under
// $TMPDIR), modeling a real out-of-core temporary block device.
type FileBlockStore struct {
	dir  string
	mu   sync.Mutex
	live int
}

// NewFileBlockStore creates (if needed) a block store rooted at dir.
func NewFileBlockStore(dir string) (*FileBlockStore, error) {
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, err
	}
	return &FileBlockStore{dir: dir}, nil
}

func (s *FileBlockStore) Write(id string, data []byte) error {
	if err := os.WriteFile(filepath.Join(s.dir, id), data, 0o600); err != nil {
		return err
	}
	s.mu.Lock()
	s.live++
	s.mu.Unlock()
	return nil
}

func (s *FileBlockStore) Read(id string) ([]byte, error) {
	return os.ReadFile(filepath.Join(s.dir, id))
}

func (s *FileBlockStore) Delete(id string) error {
	err := os.Remove(filepath.Join(s.dir, id))
	if err == nil {
		s.mu.Lock()
		s.live--
		s.mu.Unlock()
	}
	return err
}

func (s *FileBlockStore) LiveBlocks() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.live
}
