package mvcc

import (
	"bytes"
	"sync"
)

// WatchID identifies a watcher within a WatchableStore.
type WatchID int64

// AutoWatchID lets the store assign the watcher ID.
const AutoWatchID WatchID = -1

// WatchResponse is a single delivery on a watch stream.
type WatchResponse struct {
	WatchID  WatchID
	Revision int64
	Events   []Event
	// Created is set on the first response after a watch is established.
	Created bool
	// Canceled is set when the watcher is terminated by the store.
	Canceled bool
	// Compacted is set together with Canceled when the watcher fell behind
	// the compaction revision.
	Compacted       bool
	CompactRevision int64
}

const watcherChanBuf = 1024

// watcher is a single watch registration. Events are delivered to ch in
// strict (Main, Sub) order; done is closed when the watcher is torn down.
type watcher struct {
	id       WatchID
	key      []byte
	end      []byte
	minRev   int64
	prevKV   bool
	progress bool
	ch       chan WatchResponse
	done     chan struct{}
	once     sync.Once
}

func (w *watcher) send(r WatchResponse) {
	select {
	case w.ch <- r:
	case <-w.done:
	}
}

func (w *watcher) close() { w.once.Do(func() { close(w.done) }) }

func (w *watcher) matches(key []byte) bool {
	if len(w.end) == 0 {
		return bytes.Equal(key, w.key)
	}
	if isAllKeys(w.end) {
		return bytes.Compare(key, w.key) >= 0
	}
	return bytes.Compare(key, w.key) >= 0 && bytes.Compare(key, w.end) < 0
}

func (w *watcher) filterEvent(ev Event) Event {
	if w.prevKV {
		return ev
	}
	ev.PrevKv = nil
	return ev
}

// watcherGroup is a set of watchers. It is guarded by WatchableStore.mu.
type watcherGroup struct {
	watchers map[WatchID]*watcher
}

func newWatcherGroup() *watcherGroup {
	return &watcherGroup{watchers: make(map[WatchID]*watcher)}
}

func (g *watcherGroup) add(w *watcher)          { g.watchers[w.id] = w }
func (g *watcherGroup) delete(id WatchID)       { delete(g.watchers, id) }
func (g *watcherGroup) get(id WatchID) *watcher { return g.watchers[id] }
func (g *watcherGroup) size() int               { return len(g.watchers) }

// WatchStream multiplexes several watchers onto one response channel.
type WatchStream interface {
	// Watch registers a watcher for a single key, or for a range when
	// WithRange/WithPrefix is given, and returns its ID.
	Watch(key []byte, opts ...WatchOption) WatchID
	// Chan returns the shared response channel.
	Chan() <-chan WatchResponse
	// Cancel terminates a watcher.
	Cancel(id WatchID) error
	// RequestProgress asks the store to send a progress notification (an
	// event-less response carrying the current revision) for the watcher.
	RequestProgress(id WatchID) error
	// Close cancels every watcher of the stream and closes the channel.
	Close()
}

type watchCfg struct {
	key      []byte
	end      []byte
	startRev int64
	prevKV   bool
	progress bool
	watchID  WatchID
}

// WatchOption customizes a watcher.
type WatchOption func(*watchCfg)

// WithStartRevision makes the watcher replay history starting at rev
// before switching to live events. rev == 0 watches only future events.
func WithStartRevision(rev int64) WatchOption {
	return func(c *watchCfg) { c.startRev = rev }
}

// WithRange watches every key in [key, end).
func WithRange(end []byte) WatchOption {
	return func(c *watchCfg) { c.end = end }
}

// WithPrefix watches every key sharing key as prefix.
func WithPrefix() WatchOption {
	return func(c *watchCfg) { c.end = GetPrefixRangeEnd(c.key) }
}

// WithPrevKV attaches the overwritten key-value to every event.
func WithPrevKV() WatchOption {
	return func(c *watchCfg) { c.prevKV = true }
}

// WithProgressNotify marks the watcher as interested in progress
// notifications delivered through RequestProgress.
func WithProgressNotify() WatchOption {
	return func(c *watchCfg) { c.progress = true }
}

// WithWatchID requests a specific watcher ID instead of an assigned one.
func WithWatchID(id WatchID) WatchOption {
	return func(c *watchCfg) { c.watchID = id }
}

type watchStream struct {
	ws        *WatchableStore
	out       chan WatchResponse
	mu        sync.Mutex
	watchers  map[WatchID]*watcher
	wg        sync.WaitGroup
	closed    chan struct{}
	closeOnce sync.Once
}

func (s *watchStream) Watch(key []byte, opts ...WatchOption) WatchID {
	cfg := watchCfg{key: key, watchID: AutoWatchID}
	for _, opt := range opts {
		opt(&cfg)
	}
	select {
	case <-s.closed:
		return AutoWatchID
	default:
	}
	w := s.ws.watch(cfg)
	s.mu.Lock()
	s.watchers[w.id] = w
	s.mu.Unlock()
	s.wg.Add(1)
	go s.forward(w)
	return w.id
}

func (s *watchStream) Chan() <-chan WatchResponse { return s.out }

func (s *watchStream) Cancel(id WatchID) error {
	if err := s.ws.cancelWatcher(id); err != nil {
		return err
	}
	s.mu.Lock()
	delete(s.watchers, id)
	s.mu.Unlock()
	return nil
}

func (s *watchStream) RequestProgress(id WatchID) error {
	return s.ws.requestProgress(id)
}

func (s *watchStream) Close() {
	s.closeOnce.Do(func() {
		close(s.closed)
		s.ws.mu.Lock()
		delete(s.ws.streams, s)
		s.ws.mu.Unlock()
		s.mu.Lock()
		ids := make([]WatchID, 0, len(s.watchers))
		for id := range s.watchers {
			ids = append(ids, id)
		}
		s.mu.Unlock()
		for _, id := range ids {
			s.ws.cancelWatcher(id)
		}
		s.wg.Wait()
		close(s.out)
	})
}

// forward copies the watcher's ordered deliveries onto the shared stream
// channel. When the watcher is torn down, remaining buffered responses
// (such as the final cancellation) are drained before exiting.
func (s *watchStream) forward(w *watcher) {
	defer s.wg.Done()
	for {
		select {
		case resp := <-w.ch:
			if !s.deliver(resp) {
				return
			}
		case <-w.done:
			for {
				select {
				case resp := <-w.ch:
					if !s.deliver(resp) {
						return
					}
				default:
					return
				}
			}
		}
	}
}

func (s *watchStream) deliver(resp WatchResponse) bool {
	select {
	case s.out <- resp:
		return true
	case <-s.closed:
		return false
	}
}
