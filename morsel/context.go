package morsel

import (
	"context"
	"sync"
	"sync/atomic"
)

// QueryContext coordinates cancellation of one query. The first real
// error wins; a satisfied LIMIT stops the query without recording an
// error. All methods are safe for concurrent use.
type QueryContext struct {
	ctx      context.Context
	cancel   context.CancelFunc
	once     sync.Once
	err      error
	limitHit int32
}

// NewQueryContext returns a fresh QueryContext.
func NewQueryContext() *QueryContext {
	ctx, cancel := context.WithCancel(context.Background())
	return &QueryContext{ctx: ctx, cancel: cancel}
}

// Fail records err as the query error (first error wins) and atomically
// cancels all upstream and parallel morsels of the query.
func (q *QueryContext) Fail(err error) {
	if err == nil {
		return
	}
	q.once.Do(func() {
		q.err = err
		q.cancel()
	})
}

// StopLimit cancels the query because a LIMIT was satisfied; it is not an
// error.
func (q *QueryContext) StopLimit() {
	if atomic.CompareAndSwapInt32(&q.limitHit, 0, 1) {
		q.cancel()
	}
}

// Canceled reports whether the query was stopped (error or LIMIT).
func (q *QueryContext) Canceled() bool { return q.ctx.Err() != nil }

// Done returns a channel closed on cancellation.
func (q *QueryContext) Done() <-chan struct{} { return q.ctx.Done() }

// Err returns the first real error, or nil for LIMIT / clean completion.
// It must only be read after Executor.Run has returned.
func (q *QueryContext) Err() error { return q.err }

// LimitHit reports whether cancellation was caused by a satisfied LIMIT.
func (q *QueryContext) LimitHit() bool { return atomic.LoadInt32(&q.limitHit) == 1 }
