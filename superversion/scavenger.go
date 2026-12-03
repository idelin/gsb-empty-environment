package superversion

import (
	"context"
	"errors"
	"os"
	"sync"
	"sync/atomic"
	"time"
)

// Default scavenger tuning. Chunking replaces a single full-size synchronous
// truncation with many small, quota-bounded operations to protect SSD tail
// latency.
const (
	DefaultScavengerRate  int64 = 32 << 20 // 32 MiB/s
	DefaultScavengerChunk int64 = 128 << 10
)

var (
	// ErrScavengerClosed is returned when Enqueue races Scavenger.Close.
	ErrScavengerClosed = errors.New("superversion: scavenger is closed")
)

// ScavengeJob is one unreferenced or orphan file awaiting reclamation.
type ScavengeJob struct {
	Path       string
	FileNumber uint64
	Size       int64
}

// ScavengerConfig configures a Scavenger.
type ScavengerConfig struct {
	// BytesPerSecond caps the sustained reclamation throughput. Values <= 0
	// select DefaultScavengerRate.
	BytesPerSecond int64
	// ChunkSize bounds the bytes truncated in one quota grant. Values <= 0
	// select DefaultScavengerChunk.
	ChunkSize int64
	// HighWatermark, when non-nil, is evaluated when each job starts. A true
	// result switches the scavenger into emergency mode: byte quotas are
	// bypassed until SetEmergency(false) is called.
	HighWatermark func() bool
	// OnError receives per-job reclamation failures without stopping the
	// worker loop.
	OnError func(error)
}

// ScavengerStats is a point-in-time snapshot of scavenger counters.
type ScavengerStats struct {
	Enqueued          int64
	Completed         int64
	Failed            int64
	BytesReclaimed    int64
	EmergencyReclaims int64
	QueueDepth        int64
}

// Scavenger is a single-worker, rate-limited garbage reclamation queue.
type Scavenger struct {
	rate      int64
	chunkSize int64
	hw        func() bool
	onError   func(error)

	limiterMu sync.Mutex
	tokens    float64
	maxTokens float64
	rateF     float64
	last      time.Time

	mu       sync.Mutex
	cond     *sync.Cond
	queue    []ScavengeJob
	closed   bool
	inflight int64

	emergency      atomic.Bool
	enqueued       atomic.Int64
	completed      atomic.Int64
	failed         atomic.Int64
	bytesReclaimed atomic.Int64
	emergencyCount atomic.Int64

	wg sync.WaitGroup
}

// NewScavenger starts a scavenger worker.
func NewScavenger(cfg ScavengerConfig) *Scavenger {
	rate := cfg.BytesPerSecond
	if rate <= 0 {
		rate = DefaultScavengerRate
	}
	chunk := cfg.ChunkSize
	if chunk <= 0 {
		chunk = DefaultScavengerChunk
	}
	s := &Scavenger{
		rate:      rate,
		chunkSize: chunk,
		hw:        cfg.HighWatermark,
		onError:   cfg.OnError,
		maxTokens: float64(rate),
		rateF:     float64(rate),
		tokens:    float64(rate),
		last:      time.Now(),
	}
	s.cond = sync.NewCond(&s.mu)
	s.wg.Add(1)
	go s.run()
	return s
}

// Enqueue appends files for reclamation.
func (s *Scavenger) Enqueue(jobs []ScavengeJob) error {
	if len(jobs) == 0 {
		return nil
	}
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return ErrScavengerClosed
	}
	s.queue = append(s.queue, jobs...)
	s.enqueued.Add(int64(len(jobs)))
	s.cond.Signal()
	s.mu.Unlock()
	return nil
}

// SetEmergency manually toggles emergency quota bypass (e.g. on a disk
// watermark alarm). Emergency reclaims still run single-threaded but never
// wait on the token bucket.
func (s *Scavenger) SetEmergency(on bool) { s.emergency.Store(on) }

// IsEmergency reports the current emergency state.
func (s *Scavenger) IsEmergency() bool { return s.emergency.Load() }

// Stats returns a snapshot of cumulative counters and the current depth.
func (s *Scavenger) Stats() ScavengerStats {
	s.mu.Lock()
	depth := int64(len(s.queue))
	inflight := s.inflight
	s.mu.Unlock()
	return ScavengerStats{
		Enqueued:          s.enqueued.Load(),
		Completed:         s.completed.Load(),
		Failed:            s.failed.Load(),
		BytesReclaimed:    s.bytesReclaimed.Load(),
		EmergencyReclaims: s.emergencyCount.Load(),
		QueueDepth:        depth + inflight,
	}
}

// WaitIdle blocks until the queue is empty and no job is running.
func (s *Scavenger) WaitIdle() {
	s.mu.Lock()
	for len(s.queue) > 0 || s.inflight > 0 {
		s.cond.Wait()
	}
	s.mu.Unlock()
}

// Close stops accepting jobs, drains the remaining queue and waits for the
// worker to exit.
func (s *Scavenger) Close() {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		s.wg.Wait()
		return
	}
	s.closed = true
	s.cond.Broadcast()
	s.mu.Unlock()
	s.wg.Wait()
}

func (s *Scavenger) run() {
	defer s.wg.Done()
	for {
		s.mu.Lock()
		for len(s.queue) == 0 && !s.closed {
			s.cond.Wait()
		}
		if len(s.queue) == 0 && s.closed {
			s.mu.Unlock()
			return
		}
		job := s.queue[0]
		s.queue = s.queue[1:]
		s.inflight++
		s.mu.Unlock()

		s.process(job)

		s.mu.Lock()
		s.inflight--
		idle := len(s.queue) == 0 && s.inflight == 0
		s.mu.Unlock()
		if idle {
			s.cond.Broadcast()
		}
	}
}

func (s *Scavenger) process(job ScavengeJob) {
	emergency := s.emergency.Load()
	if !emergency && s.hw != nil && s.hw() {
		emergency = true
		s.emergency.Store(true)
	}

	if emergency {
		// Watermark alarm: bypass byte quotas entirely to free space fast.
		info, err := os.Stat(job.Path)
		if err != nil {
			s.fail(job, err)
			return
		}
		if err := os.Remove(job.Path); err != nil && !os.IsNotExist(err) {
			s.fail(job, err)
			return
		}
		s.bytesReclaimed.Add(info.Size())
		s.emergencyCount.Add(1)
		s.completed.Add(1)
		return
	}

	if err := s.shrinkFile(job); err != nil && !os.IsNotExist(err) {
		s.fail(job, err)
		return
	}
	s.completed.Add(1)
}

// shrinkFile truncates the file from the tail in quota-bounded chunks and
// unlinks it once it reaches zero length.
func (s *Scavenger) shrinkFile(job ScavengeJob) error {
	info, err := os.Stat(job.Path)
	if err != nil {
		return err
	}
	size := info.Size()

	var reclaimed int64
	for size > 0 {
		step := s.chunkSize
		if step > size {
			step = size
		}
		if err := s.waitTokens(context.Background(), step); err != nil {
			return err
		}
		size -= step
		if err := os.Truncate(job.Path, size); err != nil {
			if os.IsNotExist(err) {
				s.bytesReclaimed.Add(reclaimed)
				return nil
			}
			return err
		}
		reclaimed += step
	}

	if err := os.Remove(job.Path); err != nil && !os.IsNotExist(err) {
		return err
	}
	s.bytesReclaimed.Add(reclaimed)
	return nil
}

func (s *Scavenger) fail(job ScavengeJob, err error) {
	s.failed.Add(1)
	if s.onError != nil {
		s.onError(err)
	}
}

// waitTokens blocks until n bytes of quota are available, using a classic
// refill-at-rate token bucket with full-rate burst capacity.
func (s *Scavenger) waitTokens(ctx context.Context, n int64) error {
	need := float64(n)
	for {
		s.limiterMu.Lock()
		now := time.Now()
		s.tokens += now.Sub(s.last).Seconds() * s.rateF
		if s.tokens > s.maxTokens {
			s.tokens = s.maxTokens
		}
		s.last = now
		if s.tokens >= need {
			s.tokens -= need
			s.limiterMu.Unlock()
			return nil
		}
		wait := time.Duration((need - s.tokens) / s.rateF * float64(time.Second))
		s.limiterMu.Unlock()

		if wait <= 0 {
			wait = time.Millisecond
		}
		timer := time.NewTimer(wait)
		select {
		case <-ctx.Done():
			timer.Stop()
			return ctx.Err()
		case <-timer.C:
		}
	}
}
