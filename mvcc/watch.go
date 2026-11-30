package mvcc

import (
	"math"
	"sort"
	"sync"
)

// WatchID 标识一个 Watcher。
type WatchID int64

// WatchResponse 是推送给 Watcher 的一批事件或控制信号。
type WatchResponse struct {
	WatchID WatchID
	Header  Header
	Events  []*Event

	// Created 为 true 表示 Watcher 创建成功的首帧。
	Created bool
	// Canceled 为 true 表示 Watcher 被取消（压缩滞后或资源回收）。
	Canceled bool
	// CompactRevision 在因压缩取消时给出压缩水位。
	CompactRevision int64
}

// watcher 描述单个 Watch 的状态与投递通道。
type watcher struct {
	id       WatchID
	key      []byte
	rangeEnd []byte
	// startMain 是 Watcher 请求的起始 Main，不可变；压缩按它判断是否滞后。
	startMain int64
	// lastRev 已投递（或已确认不需要投递）的最后一个版本；之后只收严格更大的版本。
	lastRev Revision
	out     chan *WatchResponse
	closeMu sync.Mutex
	closed  bool
}

func (w *watcher) send(resp *WatchResponse) bool {
	w.closeMu.Lock()
	if w.closed {
		w.closeMu.Unlock()
		return false
	}
	w.out <- resp
	w.closeMu.Unlock()
	return true
}

func (w *watcher) close() {
	w.closeMu.Lock()
	if !w.closed {
		w.closed = true
		close(w.out)
	}
	w.closeMu.Unlock()
}

// eventBatch 是一次事务产生的全部事件，共享同一个 Main。
type eventBatch struct {
	main   int64
	events []*Event
}

// watchHub 是高并发 Watch 调度中心，区分 synced 实时组与 unsynced 追赶组。
type watchHub struct {
	mu       sync.Mutex
	synced   map[*watcher]struct{}
	unsynced map[*watcher]struct{}
	pending  []*eventBatch
	// 两个调度循环各自拥有独立唤醒通道，避免信号被错误协程吞掉。
	wakeSynced   chan struct{}
	wakeUnsynced chan struct{}
	stopCh       chan struct{}
}

func newWatchHub() *watchHub {
	return &watchHub{
		synced:       make(map[*watcher]struct{}),
		unsynced:     make(map[*watcher]struct{}),
		wakeSynced:   make(chan struct{}, 1),
		wakeUnsynced: make(chan struct{}, 1),
		stopCh:       make(chan struct{}),
	}
}

func signalCh(ch chan struct{}) {
	select {
	case ch <- struct{}{}:
	default:
	}
}

// signalAll 唤醒两个调度循环；多余的信号会被合并，不会堆积。
func (h *watchHub) signalAll() {
	signalCh(h.wakeSynced)
	signalCh(h.wakeUnsynced)
}

// notify 接收引擎提交的实时事务批次。
func (h *watchHub) notify(batch *eventBatch) {
	h.mu.Lock()
	h.pending = append(h.pending, batch)
	h.mu.Unlock()
	h.signalAll()
}

// add 注册新 Watcher；起始版本落后或处于未来版本时进入 unsynced 组。
func (h *watchHub) add(w *watcher, currentMain, compactMain int64) bool {
	h.mu.Lock()
	defer h.mu.Unlock()
	if compactMain != 0 && w.startMain < compactMain {
		return false
	}
	if w.lastRev.Main >= currentMain {
		h.synced[w] = struct{}{}
	} else {
		h.unsynced[w] = struct{}{}
	}
	h.signalAll()
	return true
}

// remove 从调度中心移除 Watcher，返回是否曾经注册。
func (h *watchHub) remove(w *watcher) bool {
	h.mu.Lock()
	_, ok1 := h.synced[w]
	_, ok2 := h.unsynced[w]
	delete(h.synced, w)
	delete(h.unsynced, w)
	h.mu.Unlock()
	if ok1 || ok2 {
		w.close()
	}
	return ok1 || ok2
}

// cancelCompacted 取消所有 startMain < compactMain 的滞后 Watcher。
func (h *watchHub) cancelCompacted(compactMain int64) {
	h.mu.Lock()
	var victims []*watcher
	for w := range h.synced {
		if w.startMain < compactMain {
			victims = append(victims, w)
		}
	}
	for w := range h.unsynced {
		if w.startMain < compactMain {
			victims = append(victims, w)
		}
	}
	for _, w := range victims {
		delete(h.synced, w)
		delete(h.unsynced, w)
	}
	h.mu.Unlock()
	for _, w := range victims {
		cancelFrame := &WatchResponse{
			WatchID:         w.id,
			Canceled:        true,
			CompactRevision: compactMain,
		}
		w.closeMu.Lock()
		if !w.closed {
			select {
			case w.out <- cancelFrame:
			default:
				// 消费方来不及排空也必须取消，丢弃积压帧。
				<-w.out
				w.out <- cancelFrame
			}
			w.closed = true
			close(w.out)
		}
		w.closeMu.Unlock()
	}
	h.signalAll()
}

func (h *watchHub) close() {
	select {
	case <-h.stopCh:
	default:
		close(h.stopCh)
	}
	h.mu.Lock()
	all := make([]*watcher, 0, len(h.synced)+len(h.unsynced))
	for w := range h.synced {
		all = append(all, w)
	}
	for w := range h.unsynced {
		all = append(all, w)
	}
	h.synced = make(map[*watcher]struct{})
	h.unsynced = make(map[*watcher]struct{})
	h.mu.Unlock()
	for _, w := range all {
		w.close()
	}
}

func keyInRange(key, start, end []byte) bool {
	if len(end) == 0 {
		return string(key) == string(start)
	}
	return string(key) >= string(start) && string(key) < string(end)
}

// syncedLoop 负责实时组事件分发；投递受阻的 Watcher 降级为 unsynced。
func (h *watchHub) syncedLoop(e *Engine, wg *sync.WaitGroup) {
	defer wg.Done()
	for {
		select {
		case <-h.stopCh:
			return
		case <-h.wakeSynced:
		}
		for {
			h.mu.Lock()
			if len(h.pending) == 0 {
				h.mu.Unlock()
				break
			}
			batch := h.pending[0]
			h.pending = h.pending[1:]
			currentMain := batch.main
			watchers := make([]*watcher, 0, len(h.synced))
			for w := range h.synced {
				watchers = append(watchers, w)
			}
			h.mu.Unlock()

			for _, w := range watchers {
				matched := make([]*Event, 0, len(batch.events))
				for _, ev := range batch.events {
					if ev.Rev.GreaterThan(w.lastRev) && keyInRange(ev.Kv.Key, w.key, w.rangeEnd) {
						matched = append(matched, ev)
					}
				}
				if len(matched) == 0 {
					h.mu.Lock()
					if _, ok := h.synced[w]; ok && w.lastRev.Main < currentMain {
						w.lastRev = Revision{Main: currentMain, Sub: math.MaxInt64}
					}
					h.mu.Unlock()
					continue
				}
				resp := &WatchResponse{
					WatchID: w.id,
					Header:  Header{Revision: currentMain},
					Events:  matched,
				}
				h.mu.Lock()
				_, isSynced := h.synced[w]
				if !isSynced {
					h.mu.Unlock()
					continue
				}
				select {
				case w.out <- resp:
					w.lastRev = Revision{Main: currentMain, Sub: math.MaxInt64}
				default:
					// 消费过慢：降级为 unsynced，由追赶组从 lastRev 补全。
					delete(h.synced, w)
					h.unsynced[w] = struct{}{}
					signalCh(h.wakeUnsynced)
				}
				h.mu.Unlock()
			}
		}
	}
}

// replayGroup 是一个事务（同一 Main）的回放事件组。
type replayGroup struct {
	main   int64
	events []*Event
}

// buildReplay 在引擎读锁内构造 watcher 的历史回放事件，按 (Main, Sub) 有序。
func (e *Engine) buildReplay(w *watcher) ([]replayGroup, Revision, int64) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	entries := e.index.RangeSince(w.key, w.rangeEnd, w.lastRev)
	type revKey struct {
		rev Revision
		key []byte
	}
	var all []revKey
	for _, ent := range entries {
		for _, r := range ent.revs {
			all = append(all, revKey{rev: r, key: ent.key})
		}
	}
	sort.Slice(all, func(i, j int) bool {
		return all[i].rev.LessThan(all[j].rev)
	})

	var groups []replayGroup
	var lastRev Revision = w.lastRev
	for start := 0; start < len(all); {
		end := start + 1
		for end < len(all) && all[end].rev.Main == all[start].rev.Main {
			end++
		}
		events := make([]*Event, 0, end-start)
		for k := start; k < end; k++ {
			rec := e.backend[all[k].rev]
			if rec == nil {
				continue
			}
			prev := e.prevKV(all[k].key, prevBound(rec.rev))
			events = append(events, buildEvent(rec, prev))
		}
		groupMain := all[start].rev.Main
		lastRev = Revision{Main: groupMain, Sub: math.MaxInt64}
		if len(events) > 0 {
			groups = append(groups, replayGroup{main: groupMain, events: events})
		}
		start = end
	}
	return groups, lastRev, e.compactMain
}

// unsyncedLoop 负责历史回放：从索引拉取 lastRev 之后的全部版本，
// 按 (Main, Sub) 排序回放，追平后平滑切回 synced 组。
//
// 锁协议：hub 锁与引擎锁不嵌套持有，通道发送在两把锁之外进行，
// 通道满时保留在 unsynced 组稍后重试，保证不丢不重。
func (h *watchHub) unsyncedLoop(e *Engine, wg *sync.WaitGroup) {
	defer wg.Done()
	for {
		select {
		case <-h.stopCh:
			return
		case <-h.wakeUnsynced:
		}
		for {
			h.mu.Lock()
			if len(h.unsynced) == 0 {
				h.mu.Unlock()
				break
			}
			watchers := make([]*watcher, 0, len(h.unsynced))
			for w := range h.unsynced {
				watchers = append(watchers, w)
			}
			h.mu.Unlock()

			for _, w := range watchers {
				e.mu.RLock()
				currentMain := e.main
				e.mu.RUnlock()
				// 追赶门槛必须覆盖实时循环尚未消费的批次，否则会提前切入 synced
				// 并把边界事务误判为旧事件而漏投。
				h.mu.Lock()
				if n := len(h.pending); n > 0 && h.pending[n-1].main > currentMain {
					currentMain = h.pending[n-1].main
				}
				h.mu.Unlock()

				groups, lastRev, compactMain := e.buildReplay(w)

				h.mu.Lock()
				if _, ok := h.unsynced[w]; !ok {
					h.mu.Unlock()
					continue
				}
				if compactMain != 0 && w.startMain < compactMain {
					delete(h.unsynced, w)
					h.mu.Unlock()
					w.send(&WatchResponse{
						WatchID:         w.id,
						Canceled:        true,
						CompactRevision: compactMain,
					})
					w.close()
					continue
				}
				h.mu.Unlock()

				// 锁外按顺序投递；满了就停下等待下一轮，已投递的通过 lastRev 去重。
				sentAll := true
				sentMain := w.lastRev.Main
				for _, g := range groups {
					if g.main <= w.lastRev.Main {
						continue
					}
					w.closeMu.Lock()
					blocked := w.closed
					if !blocked {
						select {
						case w.out <- &WatchResponse{
							WatchID: w.id,
							Header:  Header{Revision: g.main, CompactRevision: compactMain},
							Events:  g.events,
						}:
						default:
							blocked = true
						}
					}
					w.closeMu.Unlock()
					if blocked {
						sentAll = false
						break
					}
					sentMain = g.main
				}

				h.mu.Lock()
				if _, ok := h.unsynced[w]; !ok {
					h.mu.Unlock()
					continue
				}
				if sentAll {
					w.lastRev = lastRev
					if w.lastRev.Main >= currentMain {
						delete(h.unsynced, w)
						h.synced[w] = struct{}{}
					}
				} else {
					w.lastRev = Revision{Main: sentMain, Sub: math.MaxInt64}
				}
				h.mu.Unlock()
				if !sentAll {
					signalCh(h.wakeUnsynced)
				}
			}
		}
	}
}

// Watch 创建一个 Watcher 并返回其 ID 与事件通道。
//
// startRev 语义：startRev=0 表示从当前最新版本之后开始（只收新事件）；
// startRev>=1 表示先回放 startRev 及之后的历史事件，再平滑切入实时流。
// rangeEnd 为空表示单键 Watch，否则 Watch [key, rangeEnd) 区间。
func (e *Engine) Watch(key, rangeEnd []byte, startRev int64) (WatchID, <-chan *WatchResponse, error) {
	if len(key) == 0 {
		return 0, nil, ErrEmptyKey
	}
	e.mu.RLock()
	currentMain := e.main
	compactMain := e.compactMain
	e.mu.RUnlock()

	id := WatchID(e.watchIDSeq.Add(1))
	out := make(chan *WatchResponse, 512)
	w := &watcher{
		id:       id,
		key:      append([]byte(nil), key...),
		rangeEnd: append([]byte(nil), rangeEnd...),
		out:      out,
	}
	if startRev == 0 {
		w.lastRev = Revision{Main: currentMain, Sub: math.MaxInt64}
		w.startMain = currentMain + 1
	} else {
		// 回放起点为 startRev，因此已确认上界是 startRev-1。
		w.lastRev = Revision{Main: startRev - 1, Sub: math.MaxInt64}
		w.startMain = startRev
	}
	if compactMain != 0 && w.startMain < compactMain {
		out <- &WatchResponse{
			WatchID:         id,
			Canceled:        true,
			CompactRevision: compactMain,
		}
		close(out)
		return id, out, nil
	}
	out <- &WatchResponse{WatchID: id, Header: Header{Revision: currentMain}, Created: true}
	e.hub.add(w, currentMain, compactMain)
	return id, out, nil
}

// CancelWatch 取消 Watcher 并关闭其事件通道。
func (e *Engine) CancelWatch(id WatchID) bool {
	e.hub.mu.Lock()
	var target *watcher
	for w := range e.hub.synced {
		if w.id == id {
			target = w
			break
		}
	}
	if target == nil {
		for w := range e.hub.unsynced {
			if w.id == id {
				target = w
				break
			}
		}
	}
	e.hub.mu.Unlock()
	if target == nil {
		return false
	}
	return e.hub.remove(target)
}
