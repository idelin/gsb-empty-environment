package cassandra

import (
	"context"
	"errors"
	"sync"
	"time"
)

// Hint is a mutation stored on behalf of an unavailable target replica.
type Hint struct {
	// Target is the replica that missed the original write.
	Target string
	// Mutation is the original column-level write.
	Mutation Mutation
	// CreatedAt is the coordinator time when the hint was recorded. Both the
	// max hint window and gc_grace expiry checks use it.
	CreatedAt time.Time
	// Size is the cached SizeBytes result of Mutation.
	Size int
}

// HintStats summarizes the hint queue state for one target replica.
type HintStats struct {
	Pending    int
	Bytes      int
	SkippedGC  int
	Replayed   int
	WindowDrop int
	QuotaDrop  int
}

// HintManager owns per-target hint queues. Hints are only accepted while a
// target has been down for less than MaxHintWindow, are bounded per target by
// MaxHintBytes and stale hints older than GCGraceSeconds are skipped on
// replay so they cannot resurrect a GC-compacted tombstone.
type HintManager struct {
	clock Clock

	// MaxHintWindow mirrors Cassandra's max_hint_window_in_ms.
	MaxHintWindow time.Duration
	// GCGrace mirrors gc_grace_seconds; hints older than it are never replayed.
	GCGrace time.Duration
	// MaxHintBytes is the per-target storage quota. Zero means unlimited.
	MaxHintBytes int

	mu        sync.Mutex
	downSince map[string]time.Time
	queues    map[string][]Hint
	bytesUsed map[string]int
	stats     map[string]*HintStats
}

// NewHintManager builds a manager using the supplied windows.
func NewHintManager(clock Clock, maxHintWindow, gcGrace time.Duration, maxHintBytes int) *HintManager {
	if clock == nil {
		clock = RealClock{}
	}
	return &HintManager{
		clock:         clock,
		MaxHintWindow: maxHintWindow,
		GCGrace:       gcGrace,
		MaxHintBytes:  maxHintBytes,
		downSince:     make(map[string]time.Time),
		queues:        make(map[string][]Hint),
		bytesUsed:     make(map[string]int),
		stats:         make(map[string]*HintStats),
	}
}

func (m *HintManager) statsFor(target string) *HintStats {
	stats, ok := m.stats[target]
	if !ok {
		stats = &HintStats{}
		m.stats[target] = stats
	}
	return stats
}

// MarkDown records when a target became unavailable. Repeated calls keep the
// earliest down time so the hint window is measured from the first failure.
func (m *HintManager) MarkDown(target string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, ok := m.downSince[target]; !ok {
		m.downSince[target] = m.clock.Now()
	}
}

// MarkUp clears the downtime marker and returns whether it was present.
func (m *HintManager) MarkUp(target string) bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	_, ok := m.downSince[target]
	delete(m.downSince, target)
	return ok
}

// DownFor reports how long the target has continuously been down.
func (m *HintManager) DownFor(target string) (time.Duration, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	since, ok := m.downSince[target]
	if !ok {
		return 0, false
	}
	return m.clock.Now().Sub(since), true
}

// ErrHintWindowExpired means the target has been down longer than
// max_hint_window; Cassandra stops recording hints for it.
var ErrHintWindowExpired = errors.New("cassandra: max hint window exceeded, hint not recorded")

// ErrHintQuotaExceeded means the per-target byte quota is full.
var ErrHintQuotaExceeded = errors.New("cassandra: hint byte quota exceeded")

// Store appends a hint for target. It refuses hints once the target has been
// down beyond MaxHintWindow or when the per-target quota would be exceeded.
func (m *HintManager) Store(target string, mutation Mutation) error {
	now := m.clock.Now()
	hint := Hint{
		Target:    target,
		Mutation:  mutation.Clone(),
		CreatedAt: now,
		Size:      mutation.SizeBytes(),
	}

	m.mu.Lock()
	defer m.mu.Unlock()

	stats := m.statsFor(target)
	if since, ok := m.downSince[target]; ok && now.Sub(since) >= m.MaxHintWindow {
		stats.WindowDrop++
		return ErrHintWindowExpired
	}
	if m.MaxHintBytes > 0 && m.bytesUsed[target]+hint.Size > m.MaxHintBytes {
		stats.QuotaDrop++
		return ErrHintQuotaExceeded
	}
	m.queues[target] = append(m.queues[target], hint)
	m.bytesUsed[target] += hint.Size
	stats.Pending++
	stats.Bytes = m.bytesUsed[target]
	return nil
}

// Pending returns a copy of the queued hints for target in FIFO order.
func (m *HintManager) Pending(target string) []Hint {
	m.mu.Lock()
	defer m.mu.Unlock()
	queue := m.queues[target]
	out := make([]Hint, len(queue))
	copy(out, queue)
	return out
}

// PendingCount returns the number of hints buffered for target.
func (m *HintManager) PendingCount(target string) int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return len(m.queues[target])
}

// Stats returns a snapshot of the counters for target.
func (m *HintManager) Stats(target string) HintStats {
	m.mu.Lock()
	defer m.mu.Unlock()
	stats := *m.statsFor(target)
	stats.Pending = len(m.queues[target])
	stats.Bytes = m.bytesUsed[target]
	return stats
}

// ReplayResult summarizes one Replay invocation.
type ReplayResult struct {
	Target         string
	Replayed       int
	SkippedExpired int
	Failed         int
}

// Replay delivers every pending hint for target in FIFO order through writer.
// Hints older than GCGrace are dropped without delivery so a stale write can
// never overwrite a tombstone that has already been compacted away. Delivery
// is idempotent because each hint is a normal LWW mutation. Failed hints stay
// queued and are retried on the next Replay; successful and expired hints
// are removed.
func (m *HintManager) Replay(ctx context.Context, target string, writer HintWriter) (ReplayResult, error) {
	result := ReplayResult{Target: target}
	if writer == nil {
		return result, errors.New("cassandra: hint replay requires a writer")
	}

	m.mu.Lock()
	queue := append([]Hint(nil), m.queues[target]...)
	m.mu.Unlock()

	now := m.clock.Now()
	kept := make([]Hint, 0, len(queue))
	expiredBytes := 0
	replayedBytes := 0
	for _, hint := range queue {
		if now.Sub(hint.CreatedAt) >= m.GCGrace {
			result.SkippedExpired++
			expiredBytes += hint.Size
			continue
		}
		if err := writer.WriteHint(ctx, target, hint.Mutation); err != nil {
			result.Failed++
			kept = append(kept, hint)
			continue
		}
		result.Replayed++
		replayedBytes += hint.Size
	}

	m.mu.Lock()
	stats := m.statsFor(target)
	m.queues[target] = kept
	m.bytesUsed[target] -= expiredBytes + replayedBytes
	if m.bytesUsed[target] < 0 {
		m.bytesUsed[target] = 0
	}
	stats.SkippedGC += result.SkippedExpired
	stats.Replayed += result.Replayed
	stats.Bytes = m.bytesUsed[target]
	m.mu.Unlock()
	return result, nil
}
