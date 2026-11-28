package xdsbalancer

import (
	"context"
	"errors"
	"sync"
)

// ErrCircuitBreakerClosed is returned when Acquire is called after Close.
var ErrCircuitBreakerClosed = errors.New("xdsbalancer: circuit breaker is closed")

// CircuitBreakerConfig mirrors the xDS request circuit-breaker limits.
//
// MaxRequests limits concurrently active requests. A value <= 0 means
// unlimited. MaxPendingRequests limits requests waiting for an active slot; a
// value <= 0 rejects immediately when all slots are busy.
type CircuitBreakerConfig struct {
	MaxRequests        int
	MaxPendingRequests int
}

// CircuitBreakerStats is a snapshot of breaker occupancy and counters.
type CircuitBreakerStats struct {
	MaxRequests        int
	MaxPendingRequests int
	Active             int
	Pending            int
	Admitted           uint64
	Rejected           uint64
	Completed          uint64
}

type breakerWaiter struct {
	id       uint64
	ready    chan struct{}
	admitted bool
}

// CircuitBreaker is a concurrency-safe request limiter with a bounded pending
// queue. Pending requests are admitted in FIFO order.
type CircuitBreaker struct {
	mu        sync.Mutex
	cfg       CircuitBreakerConfig
	active    int
	pending   int
	nextID    uint64
	queue     []*breakerWaiter
	admitted  uint64
	rejected  uint64
	completed uint64
	closed    bool
}

// NewCircuitBreaker creates a breaker.
func NewCircuitBreaker(cfg CircuitBreakerConfig) *CircuitBreaker {
	return &CircuitBreaker{cfg: cfg}
}

// Config returns the immutable breaker configuration.
func (b *CircuitBreaker) Config() CircuitBreakerConfig {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.cfg
}

// Acquire reserves one active request slot. If all slots are occupied it waits
// in the bounded pending queue until a slot is released or ctx is done.
// Successful callers must call Release exactly once.
func (b *CircuitBreaker) Acquire(ctx context.Context) error {
	if ctx == nil {
		ctx = context.Background()
	}
	if err := ctx.Err(); err != nil {
		return err
	}

	b.mu.Lock()
	if b.closed {
		b.mu.Unlock()
		return ErrCircuitBreakerClosed
	}
	if b.cfg.MaxRequests <= 0 {
		b.active++
		b.admitted++
		b.mu.Unlock()
		return nil
	}
	if b.active < b.cfg.MaxRequests {
		b.active++
		b.admitted++
		b.mu.Unlock()
		return nil
	}
	if b.cfg.MaxPendingRequests <= 0 || b.pending >= b.cfg.MaxPendingRequests {
		b.rejected++
		b.mu.Unlock()
		return ErrTooManyPendingRequests
	}

	b.nextID++
	waiter := &breakerWaiter{id: b.nextID, ready: make(chan struct{})}
	b.queue = append(b.queue, waiter)
	b.pending++
	b.mu.Unlock()

	select {
	case <-waiter.ready:
		// Waking and context cancellation can race. Cancellation wins so the
		// request never observes a slot it cannot use.
		b.mu.Lock()
		closed := b.closed
		admitted := waiter.admitted
		if !closed {
			b.admitted++
		}
		b.mu.Unlock()
		if closed {
			if admitted {
				b.releaseSlot()
			}
			return ErrCircuitBreakerClosed
		}
		if err := ctx.Err(); err != nil {
			b.releaseSlot()
			return err
		}
		return nil
	case <-ctx.Done():
		b.mu.Lock()
		if b.closed {
			if waiter.admitted {
				b.releaseLocked()
			}
			b.mu.Unlock()
			return ErrCircuitBreakerClosed
		}
		if waiter.admitted {
			// The slot was transferred by Release. Pass it to the next waiter.
			b.releaseLocked()
		} else {
			if b.removeWaiterLocked(waiter.id) && b.pending > 0 {
				b.pending--
			}
		}
		b.mu.Unlock()
		return ctx.Err()
	}
}

// AcquireContext is an alias for Acquire.
func (b *CircuitBreaker) AcquireContext(ctx context.Context) error {
	return b.Acquire(ctx)
}

// AcquireRelease is Acquire with an idempotent release closure.
func (b *CircuitBreaker) AcquireRelease(ctx context.Context) (func(), error) {
	if err := b.Acquire(ctx); err != nil {
		return nil, err
	}
	var once sync.Once
	return func() {
		once.Do(b.Release)
	}, nil
}

// TryAcquire reserves a slot without waiting or using the pending queue.
func (b *CircuitBreaker) TryAcquire() bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return false
	}
	if b.cfg.MaxRequests > 0 && b.active >= b.cfg.MaxRequests {
		b.rejected++
		return false
	}
	b.active++
	b.admitted++
	return true
}

// Allow is an alias for TryAcquire.
func (b *CircuitBreaker) Allow() bool {
	return b.TryAcquire()
}

// Release returns one active slot and, if present, admits the oldest waiter.
func (b *CircuitBreaker) Release() {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.active > 0 {
		b.completed++
	}
	b.releaseLocked()
}

func (b *CircuitBreaker) releaseSlot() {
	b.mu.Lock()
	b.releaseLocked()
	b.mu.Unlock()
}

func (b *CircuitBreaker) releaseLocked() {
	if len(b.queue) > 0 {
		waiter := b.queue[0]
		b.queue = b.queue[1:]
		b.pending--
		waiter.admitted = true
		close(waiter.ready)
		return
	}
	if b.active > 0 {
		b.active--
	}
}

func (b *CircuitBreaker) removeWaiterLocked(id uint64) bool {
	for i, waiter := range b.queue {
		if waiter.id == id {
			copy(b.queue[i:], b.queue[i+1:])
			b.queue[len(b.queue)-1] = nil
			b.queue = b.queue[:len(b.queue)-1]
			return true
		}
	}
	return false
}

// Stats returns an atomic-looking snapshot of the breaker.
func (b *CircuitBreaker) Stats() CircuitBreakerStats {
	b.mu.Lock()
	defer b.mu.Unlock()
	return CircuitBreakerStats{
		MaxRequests:        b.cfg.MaxRequests,
		MaxPendingRequests: b.cfg.MaxPendingRequests,
		Active:             b.active,
		Pending:            b.pending,
		Admitted:           b.admitted,
		Rejected:           b.rejected,
		Completed:          b.completed,
	}
}

// Execute acquires a slot, runs fn, and always releases the slot.
func (b *CircuitBreaker) Execute(ctx context.Context, fn func() error) error {
	if err := b.Acquire(ctx); err != nil {
		return err
	}
	defer b.Release()
	if fn == nil {
		return nil
	}
	return fn()
}

// Close rejects new acquisitions and wakes all pending requests with
// ErrCircuitBreakerClosed.
func (b *CircuitBreaker) Close() {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return
	}
	b.closed = true
	for _, waiter := range b.queue {
		close(waiter.ready)
	}
	b.queue = nil
	b.pending = 0
}

// Reset restores counters and occupancy. It must only be used when no requests
// are in flight.
func (b *CircuitBreaker) Reset() {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.active = 0
	b.pending = 0
	b.queue = nil
	b.admitted = 0
	b.rejected = 0
	b.completed = 0
	b.closed = false
}
