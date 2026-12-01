package dnscache

import (
	"context"
	"sync"
)

// call represents one in-flight keyed operation shared by all callers that
// ask for the same key while it is running.
type call struct {
	done chan struct{}
	val  any
	err  error
}

// Group deduplicates concurrent work: only one invocation of fn runs for a
// given key at a time, and every concurrent caller receives its result.
// This is the classic singleflight pattern used to suppress cache
// stampedes when several requests miss the cache simultaneously.
type Group struct {
	mu    sync.Mutex
	calls map[string]*call
}

// NewGroup creates an empty singleflight group.
func NewGroup() *Group {
	return &Group{calls: make(map[string]*call)}
}

// Do runs fn under the key if no call for that key is in flight, otherwise
// waits for the existing call. When fn panics the panic is recovered, all
// waiters are released with the panic value as an error, and the key is
// removed so subsequent calls can retry.
func (g *Group) Do(key string, fn func() (any, error)) (any, error) {
	g.mu.Lock()
	if g.calls == nil {
		g.calls = make(map[string]*call)
	}
	if c, ok := g.calls[key]; ok {
		g.mu.Unlock()
		<-c.done
		return c.val, c.err
	}
	c := &call{done: make(chan struct{})}
	g.calls[key] = c
	g.mu.Unlock()

	defer func() {
		if r := recover(); r != nil {
			c.err = errPanic{value: r}
		}
		close(c.done)
		g.mu.Lock()
		delete(g.calls, key)
		g.mu.Unlock()
	}()

	c.val, c.err = fn()
	return c.val, c.err
}

// DoCtx is Do with cancellation support. A canceled context returns without
// interrupting the shared call; the result still becomes available to other
// waiters.
func (g *Group) DoCtx(ctx context.Context, key string, fn func() (any, error)) (any, error) {
	g.mu.Lock()
	if g.calls == nil {
		g.calls = make(map[string]*call)
	}
	if c, ok := g.calls[key]; ok {
		g.mu.Unlock()
		select {
		case <-c.done:
			return c.val, c.err
		case <-ctx.Done():
			return nil, ctx.Err()
		}
	}
	c := &call{done: make(chan struct{})}
	g.calls[key] = c
	g.mu.Unlock()

	defer func() {
		if r := recover(); r != nil {
			c.err = errPanic{value: r}
		}
		close(c.done)
		g.mu.Lock()
		delete(g.calls, key)
		g.mu.Unlock()
	}()

	c.val, c.err = fn()
	return c.val, c.err
}

type errPanic struct{ value any }

func (e errPanic) Error() string { return "singleflight: panicked in shared call" }
