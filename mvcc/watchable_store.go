package mvcc

import (
	"math"
	"sync"
	"time"
)

// WatchableStore wraps a Store with watch support. Writes made through the
// WatchableStore are fanned out to synced watchers immediately and are
// replayed to unsynced (catching-up) watchers from the event log.
type WatchableStore struct {
	*Store

	mu       sync.Mutex
	synced   *watcherGroup
	unsynced *watcherGroup

	nextWatchID WatchID
	streams     map[*watchStream]struct{}

	stopc              chan struct{}
	closeOnce          sync.Once
	leaseCheckInterval time.Duration
}

// NewWatchableStore creates a WatchableStore with a background lease
// expirer.
func NewWatchableStore() *WatchableStore {
	s := &WatchableStore{
		Store:              NewStore(),
		synced:             newWatcherGroup(),
		unsynced:           newWatcherGroup(),
		streams:            make(map[*watchStream]struct{}),
		stopc:              make(chan struct{}),
		leaseCheckInterval: 100 * time.Millisecond,
	}
	go s.runLeaseExpirer()
	return s
}

// NewWatchStream creates a stream multiplexing watchers of this store.
func (s *WatchableStore) NewWatchStream() WatchStream {
	st := &watchStream{
		ws:       s,
		out:      make(chan WatchResponse, 128),
		watchers: make(map[WatchID]*watcher),
		closed:   make(chan struct{}),
	}
	s.mu.Lock()
	s.streams[st] = struct{}{}
	s.mu.Unlock()
	return st
}

// Put creates or updates key and notifies watchers.
func (s *WatchableStore) Put(key, value []byte, lease LeaseID) (int64, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	rev, err := s.Store.Put(key, value, lease)
	if err != nil {
		return 0, err
	}
	s.notify(rev, s.Store.Changes())
	s.syncWatchers()
	return rev, nil
}

// DeleteRange deletes every key in [key, end) and notifies watchers.
func (s *WatchableStore) DeleteRange(key, end []byte) (int64, int64, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	n, rev, err := s.Store.DeleteRange(key, end)
	if err != nil {
		return 0, 0, err
	}
	s.notify(rev, s.Store.Changes())
	s.syncWatchers()
	return n, rev, nil
}

// Txn starts a transaction whose committed writes notify watchers.
func (s *WatchableStore) Txn() Txn { return &txn{s: s.Store, ws: s} }

// Compact compacts the store and cancels every unsynced watcher that is
// lagging behind rev.
func (s *WatchableStore) Compact(rev int64) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.Store.Compact(rev); err != nil {
		return err
	}
	s.syncWatchers()
	return nil
}

// RevokeLease deletes every key attached to the lease in a single batch
// (one shared main revision) and notifies watchers.
func (s *WatchableStore) RevokeLease(id LeaseID) (int64, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	rev, err := s.Store.RevokeLease(id)
	if err != nil {
		return 0, err
	}
	s.notify(rev, s.Store.Changes())
	s.syncWatchers()
	return rev, nil
}

// Close stops the lease expirer and closes every watch stream.
func (s *WatchableStore) Close() {
	s.closeOnce.Do(func() {
		close(s.stopc)
		s.mu.Lock()
		streams := make([]*watchStream, 0, len(s.streams))
		for st := range s.streams {
			streams = append(streams, st)
		}
		s.mu.Unlock()
		for _, st := range streams {
			st.Close()
		}
	})
}

// watch registers a watcher. A watcher whose start revision is already
// compacted is canceled immediately; otherwise it starts in the unsynced
// group and is caught up synchronously.
func (s *WatchableStore) watch(cfg watchCfg) *watcher {
	s.mu.Lock()
	defer s.mu.Unlock()
	id := cfg.watchID
	if id == AutoWatchID {
		id = s.nextWatchID
		s.nextWatchID++
	}
	w := &watcher{
		id:       id,
		key:      append([]byte(nil), cfg.key...),
		end:      append([]byte(nil), cfg.end...),
		prevKV:   cfg.prevKV,
		progress: cfg.progress,
		ch:       make(chan WatchResponse, watcherChanBuf),
		done:     make(chan struct{}),
	}
	compactRev := s.Store.CompactRev()
	if cfg.startRev != 0 && cfg.startRev <= compactRev {
		w.send(WatchResponse{
			WatchID:         id,
			Revision:        s.Store.Rev(),
			Canceled:        true,
			Compacted:       true,
			CompactRevision: compactRev,
		})
		w.close()
		return w
	}
	w.minRev = cfg.startRev
	if w.minRev == 0 {
		w.minRev = s.Store.Rev() + 1
	}
	s.unsynced.add(w)
	w.send(WatchResponse{WatchID: id, Created: true, Revision: s.Store.Rev()})
	s.syncWatchers()
	return w
}

func (s *WatchableStore) cancelWatcher(id WatchID) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	w := s.synced.get(id)
	if w == nil {
		w = s.unsynced.get(id)
	}
	if w == nil {
		return ErrWatcherNotFound
	}
	s.synced.delete(id)
	s.unsynced.delete(id)
	w.close()
	return nil
}

func (s *WatchableStore) requestProgress(id WatchID) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	w := s.synced.get(id)
	if w == nil {
		w = s.unsynced.get(id)
	}
	if w == nil {
		return ErrWatcherNotFound
	}
	w.send(WatchResponse{WatchID: id, Revision: s.Store.Rev()})
	return nil
}

// notify pushes a committed write batch to every matching synced watcher.
// The caller must hold s.mu.
func (s *WatchableStore) notify(rev int64, evs []Event) {
	if len(evs) == 0 {
		return
	}
	for _, w := range s.synced.watchers {
		var matched []Event
		for _, ev := range evs {
			if w.matches(ev.Kv.Key) {
				matched = append(matched, w.filterEvent(ev))
			}
		}
		if len(matched) > 0 {
			w.send(WatchResponse{WatchID: w.id, Revision: rev, Events: matched})
		}
	}
}

// syncWatchers replays logged events to unsynced watchers and graduates
// caught-up watchers into the synced group. Watchers lagging behind the
// compaction revision are canceled. The caller must hold s.mu; together
// with notify this makes the unsynced->synced handoff atomic with respect
// to writes, so no event is lost, duplicated or reordered.
func (s *WatchableStore) syncWatchers() {
	if s.unsynced.size() == 0 {
		return
	}
	curRev := s.Store.Rev()
	compactRev := s.Store.CompactRev()
	for id, w := range s.unsynced.watchers {
		if w.minRev <= compactRev {
			w.send(WatchResponse{
				WatchID:         id,
				Revision:        curRev,
				Canceled:        true,
				Compacted:       true,
				CompactRevision: compactRev,
			})
			s.unsynced.delete(id)
			w.close()
		}
	}
	if s.unsynced.size() == 0 {
		return
	}
	minRev := int64(math.MaxInt64)
	for _, w := range s.unsynced.watchers {
		if w.minRev < minRev {
			minRev = w.minRev
		}
	}
	if minRev > curRev {
		// Nothing to replay: everyone is already caught up.
		for id, w := range s.unsynced.watchers {
			s.synced.add(w)
			s.unsynced.delete(id)
		}
		return
	}
	evs := s.Store.eventsSince(minRev)
	for id, w := range s.unsynced.watchers {
		var matched []Event
		for _, ev := range evs {
			if ev.Kv.ModRevision < w.minRev {
				continue
			}
			if !w.matches(ev.Kv.Key) {
				continue
			}
			matched = append(matched, w.filterEvent(ev))
		}
		if len(matched) > 0 {
			w.send(WatchResponse{WatchID: id, Revision: curRev, Events: matched})
		}
		w.minRev = curRev + 1
		s.synced.add(w)
		s.unsynced.delete(id)
	}
}

func (s *WatchableStore) runLeaseExpirer() {
	t := time.NewTicker(s.leaseCheckInterval)
	defer t.Stop()
	for {
		select {
		case <-s.stopc:
			return
		case now := <-t.C:
			for _, id := range s.Store.ExpiredLeases(now) {
				s.RevokeLease(id)
			}
		}
	}
}
