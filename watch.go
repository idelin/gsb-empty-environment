package mvkv

import (
	"context"
	"strings"
	"sync"
)

// defaultWatchQueueLen is the per-watcher backlog of watch responses. The
// queue absorbs transient consumer slowdown without blocking the engine lock.
const defaultWatchQueueLen = 1024

// WatchOption configures a Watch call.
type WatchOption func(*watchConfig)

type watchConfig struct {
	prefix   bool
	startRev int64
}

// WithPrefix turns the watch into a prefix watch matching every key that has
// the watched key as prefix. Without it the watch matches the key exactly.
func WithPrefix() WatchOption {
	return func(c *watchConfig) { c.prefix = true }
}

// WithStartRevision starts the watch from an arbitrary historical revision.
// The watcher first replays every matching, uncompacted event at revisions
// >= startRev and <= currentRevision, then seamlessly continues with live
// events. A startRev <= CompactRevision rejects the watch with ErrCompacted.
func WithStartRevision(rev int64) WatchOption {
	return func(c *watchConfig) { c.startRev = rev }
}

// WatchResponse is one message delivered on a watch channel.
type WatchResponse struct {
	// WatchID is the unique identifier of the producing watcher.
	WatchID int64
	// Revision is the revision whose events this message carries.
	Revision int64
	// Events are the matching changes at Revision, in mutation order.
	Events []*Event
	// Compacted is non-nil when the watch was rejected/cancelled because
	// history was compacted past its start revision.
	Compacted *CompactionError
	// Canceled is set when the context ends or the watcher is shut down.
	Canceled bool
	// Created marks the first response of a successfully started watch.
	Created bool
}

// WatchChan is the channel on which watch responses are delivered.
type WatchChan <-chan *WatchResponse

// watcher holds per-watcher state. The engine RWMutex is always taken before
// the watcher mutex (engine lock first in lock ordering), so there is no lock
// cycle.
type watcher struct {
	id       int64
	key      string
	prefix   bool
	startRev int64

	mu     sync.Mutex
	cond   chan struct{}
	queue  []*WatchResponse
	closed bool
	// lastQueuedRev is the highest revision ever enqueued; it is the
	// authoritative replay/live dedup boundary.
	lastQueuedRev int64

	out   chan *WatchResponse
	stopC chan struct{}
}

// match reports whether key changes should be delivered to this watcher.
func (w *watcher) match(key []byte) bool {
	ks := string(key)
	if w.prefix {
		return strings.HasPrefix(ks, w.key)
	}
	return ks == w.key
}

// enqueue appends a revision response to the watcher backlog. It never blocks
// on the consumer: if the backlog is full the watcher is dropped rather than
// stalling engine mutations.
func (w *watcher) enqueue(rev int64, events []*Event) {
	resp := &WatchResponse{WatchID: w.id, Revision: rev, Events: cloneEvents(events)}

	w.mu.Lock()
	defer w.mu.Unlock()
	if w.closed {
		return
	}
	if len(w.queue) >= defaultWatchQueueLen {
		// Backpressure: drop the watch rather than hold up the engine.
		w.closed = true
		close(w.stopC)
		return
	}
	w.queue = append(w.queue, resp)
	w.lastQueuedRev = rev

	select {
	case w.cond <- struct{}{}:
	default:
	}
}

// finish marks the watcher stopped and closes its control channel. Further
// enqueues become no-ops. It is idempotent.
func (w *watcher) finish() {
	w.mu.Lock()
	already := w.closed
	w.closed = true
	w.mu.Unlock()
	if !already {
		close(w.stopC)
	}
}

// pump moves queued responses onto the output channel one at a time, in
// revision order, until the watcher finishes and fully drains.
func (w *watcher) pump() {
	for {
		var next *WatchResponse
		w.mu.Lock()
		if len(w.queue) > 0 {
			next = w.queue[0]
			w.queue = w.queue[1:]
		}
		done := w.closed && len(w.queue) == 0
		w.mu.Unlock()

		if next != nil {
			w.out <- next
			continue
		}
		if done {
			close(w.out)
			return
		}

		select {
		case <-w.cond:
		case <-w.stopC:
		}
	}
}

// Watch opens a watcher. The channel receives one response per revision that
// produced a matching event. When WithStartRevision is used, history at
// revisions [startRev, currentRevision] is replayed first; because the watcher
// is registered for live delivery before history is read, every subsequent
// revision is delivered exactly once (the live/replay boundary is
// deduplicated by revision). The watch ends when ctx is cancelled, history is
// compacted past it, or the engine is closed.
func (e *Engine) Watch(ctx context.Context, key []byte, opts ...WatchOption) (WatchChan, int64, error) {
	cfg := watchConfig{}
	for _, opt := range opts {
		opt(&cfg)
	}

	e.mu.Lock()
	if e.closed {
		e.mu.Unlock()
		return nil, 0, ErrEngineClosed
	}

	if cfg.startRev == 0 {
		// Default: live events only, starting after the current revision.
		cfg.startRev = e.rev + 1
	} else if cfg.startRev <= e.compactRev {
		err := e.compacted(cfg.startRev)
		e.mu.Unlock()
		return nil, 0, err
	} else if cfg.startRev > e.rev+1 {
		e.mu.Unlock()
		return nil, 0, ErrFutureRev
	}

	e.nextWatch++
	id := e.nextWatch
	w := &watcher{
		id:       id,
		key:      string(key),
		prefix:   cfg.prefix,
		startRev: cfg.startRev,
		cond:     make(chan struct{}, 1),
		out:      make(chan *WatchResponse, defaultWatchQueueLen),
		stopC:    make(chan struct{}),
	}

	// Register before snapshotting history. A mutation that lands after this
	// point is enqueued live; one at or before currentRevision is in the
	// snapshot. The revision-based dedup below makes the overlap harmless.
	e.watchers[id] = w
	currentAtStart := e.rev

	// Snapshot historical events under the same lock. Slice headers are safe
	// to retain because history entries are append-only and never mutated in
	// place after dispatch.
	type revEvents struct {
		rev    int64
		events []*Event
	}
	replay := make([]revEvents, 0, currentAtStart-cfg.startRev+1)
	for rev := cfg.startRev; rev <= currentAtStart; rev++ {
		if events := e.history[rev]; len(events) > 0 {
			replay = append(replay, revEvents{rev: rev, events: events})
		}
	}
	e.mu.Unlock()

	go w.pump()

	// Replay phase. lastQueuedRev tracks the highest revision put into the
	// queue, so a live event already enqueued for the same (or a newer)
	// revision is never duplicated regardless of how fast the consumer drains.
	createdSent := false
	for _, re := range replay {
		matched := make([]*Event, 0, len(re.events))
		for _, ev := range re.events {
			if w.match(ev.Kv.Key) {
				matched = append(matched, ev)
			}
		}
		if len(matched) == 0 {
			continue
		}
		resp := &WatchResponse{
			WatchID:  id,
			Revision: re.rev,
			Events:   cloneEvents(matched),
		}
		if !createdSent {
			resp.Created = true
			createdSent = true
		}
		w.mu.Lock()
		skip := w.closed
		if !skip {
			// Drop replay revisions already delivered live.
			skip = w.lastQueuedRev >= re.rev
		}
		if !skip {
			w.queue = append(w.queue, resp)
			w.lastQueuedRev = re.rev
		}
		w.mu.Unlock()
		if !skip {
			select {
			case w.cond <- struct{}{}:
			default:
			}
		}
	}

	if !createdSent {
		// No historical match: still send a created marker so callers can
		// distinguish an active watch from a rejected one.
		w.mu.Lock()
		if !w.closed {
			w.queue = append(w.queue, &WatchResponse{
				WatchID:  id,
				Revision: currentAtStart,
				Created:  true,
			})
		}
		w.mu.Unlock()
		select {
		case w.cond <- struct{}{}:
		default:
		}
	}

	// Context cancellation unregisters and terminates the watch.
	go func() {
		select {
		case <-ctx.Done():
			e.removeWatcher(id, true)
		case <-w.stopC:
		}
	}()

	return WatchChan(w.out), id, nil
}

// removeWatcher unregisters a watcher and schedules its final response. It is
// idempotent and safe to call from any goroutine.
func (e *Engine) removeWatcher(id int64, canceled bool) {
	e.mu.Lock()
	w, ok := e.watchers[id]
	if ok {
		delete(e.watchers, id)
	}
	e.mu.Unlock()
	if !ok {
		return
	}
	if canceled {
		w.mu.Lock()
		if !w.closed {
			w.queue = append(w.queue, &WatchResponse{WatchID: id, Canceled: true})
		}
		w.mu.Unlock()
		select {
		case w.cond <- struct{}{}:
		default:
		}
	}
	w.finish()
}

// cancelWatchersCompacted terminates watchers whose requested start revision
// has fallen under the new compaction watermark. Called with e.mu held in
// write mode; it only touches watcher queues and never blocks on consumers.
func (e *Engine) cancelWatchersCompacted(watermark int64) {
	for id, w := range e.watchers {
		if w.startRev > watermark {
			continue
		}
		w.mu.Lock()
		if w.closed {
			w.mu.Unlock()
			continue
		}
		w.queue = append(w.queue, &WatchResponse{
			WatchID:   w.id,
			Compacted: &CompactionError{CompactRevision: watermark},
		})
		w.mu.Unlock()

		select {
		case w.cond <- struct{}{}:
		default:
		}
		delete(e.watchers, id)
		w.finish()
	}
}

func cloneEvents(events []*Event) []*Event {
	out := make([]*Event, 0, len(events))
	for _, ev := range events {
		cp := &Event{Type: ev.Type, Kv: ev.Kv.clone(), PrevKv: ev.PrevKv.clone()}
		out = append(out, cp)
	}
	return out
}
