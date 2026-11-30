package mvcc

import (
	"math"
	"sync"
	"sync/atomic"
	"time"
)

// EventType 是 Watch 事件类型。
type EventType int

const (
	// EventTypePut 键创建或修改。
	EventTypePut EventType = iota
	// EventTypeDelete 键被删除（含租约到期级联删除）。
	EventTypeDelete
)

// KeyValue 是某个版本时刻的键值及其生命周期元数据。
type KeyValue struct {
	Key            []byte
	Value          []byte
	CreateRevision int64
	ModRevision    int64
	Version        int64
	Lease          int64
}

// Event 是单键单版本的变更事件，按 (Main, Sub) 严格有序。
type Event struct {
	Type   EventType
	Rev    Revision
	Kv     *KeyValue
	PrevKv *KeyValue
}

// RangeResponse 是快照范围读结果。
type RangeResponse struct {
	Header Header
	Kvs    []*KeyValue
	Count  int64
}

// PutResponse 是写入结果。
type PutResponse struct {
	Header Header
	PrevKv *KeyValue
}

// DeleteResponse 是单键删除结果。
type DeleteResponse struct {
	Header  Header
	Deleted bool
	PrevKv  *KeyValue
}

// DeleteRangeResponse 是区间删除结果。
type DeleteRangeResponse struct {
	Header  Header
	Deleted int64
	PrevKvs []*KeyValue
	Events  []*Event
}

// CompactResponse 是压缩结果。
type CompactResponse struct {
	Header          Header
	CompactRevision int64
}

// record 是后端版本日志中的一条不可变记录。
type record struct {
	rev       Revision
	key       []byte
	value     []byte
	createRev int64
	modRev    int64
	version   int64
	lease     int64
	tomb      bool
}

func (r *record) kv() *KeyValue {
	return &KeyValue{
		Key:            append([]byte(nil), r.key...),
		Value:          append([]byte(nil), r.value...),
		CreateRevision: r.createRev,
		ModRevision:    r.modRev,
		Version:        r.version,
		Lease:          r.lease,
	}
}

// Engine 是零外部依赖的内存 MVCC 引擎。
type Engine struct {
	// mu 保护 main/sub、backend、index 的结构变更与租约级联删除。
	mu          sync.RWMutex
	main        int64
	sub         int64
	compactMain int64

	index   *treeIndex
	backend map[Revision]*record

	leases *leaseManager
	hub    *watchHub

	watchIDSeq atomic.Int64
	leaseSeq   atomic.Int64

	leaseTick time.Duration
	stopCh    chan struct{}
	stopOnce  sync.Once
	wg        sync.WaitGroup
}

// NewEngine 创建并启动一个 MVCC 引擎（含 Watch 调度与租约过期后台协程）。
func NewEngine() *Engine {
	return newEngine(time.Millisecond * 100)
}

func newEngine(leaseTick time.Duration) *Engine {
	e := &Engine{
		index:     newTreeIndex(),
		backend:   make(map[Revision]*record),
		leaseTick: leaseTick,
		stopCh:    make(chan struct{}),
	}
	e.leases = newLeaseManager(e)
	e.hub = newWatchHub()
	e.wg.Add(2)
	go e.hub.syncedLoop(e, &e.wg)
	go e.hub.unsyncedLoop(e, &e.wg)
	e.wg.Add(1)
	go e.leaseLoop(&e.wg)
	return e
}

// Close 停止全部后台协程并关闭 Watch 通道，可重复调用。
func (e *Engine) Close() {
	e.stopOnce.Do(func() {
		close(e.stopCh)
		e.hub.close()
	})
	e.wg.Wait()
}

// CurrentRevision 返回引擎当前最新事务版本（Main）。
func (e *Engine) CurrentRevision() int64 {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.main
}

// CompactRevision 返回当前压缩水位。
func (e *Engine) CompactRevision() int64 {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.compactMain
}

func (e *Engine) headerLocked() Header {
	return Header{Revision: e.main, CompactRevision: e.compactMain}
}

// beginBatch 开启一个新事务：Main 递增、Sub 归零。调用方须持有 mu。
func (e *Engine) beginBatch() int64 {
	e.main++
	e.sub = 0
	return e.main
}

// nextRev 在当前事务内分配下一个 (Main, Sub)。调用方须持有 mu。
func (e *Engine) nextRev() Revision {
	e.sub++
	return Revision{Main: e.main, Sub: e.sub}
}

// rollbackBatch 在事务没有产生任何实际修改时回滚 Main。
func (e *Engine) rollbackBatch() {
	if e.sub == 0 {
		e.main--
	}
}

// commit 把事务内产生的事件发布给 Watch 调度中心。
func (e *Engine) commit(events []*Event) {
	if len(events) == 0 {
		e.rollbackBatch()
		return
	}
	e.hub.notify(&eventBatch{main: e.main, events: events})
}

// prevBound 返回 rev 之前（不含 rev）的最大二元版本上界。
func prevBound(rev Revision) Revision {
	if rev.Sub > 1 {
		return Revision{Main: rev.Main, Sub: rev.Sub - 1}
	}
	return Revision{Main: rev.Main - 1, Sub: math.MaxInt64}
}

// prevKV 查询 atRev 时刻键的最新存活值，已删除或不存在时返回 nil。
func (e *Engine) prevKV(key []byte, atRev Revision) *KeyValue {
	mod, _, _, err := e.index.Get(key, atRev)
	if err != nil {
		return nil
	}
	rec := e.backend[mod]
	if rec == nil || rec.tomb {
		return nil
	}
	return rec.kv()
}

func buildEvent(rec *record, prev *KeyValue) *Event {
	ev := &Event{Rev: rec.rev, Kv: rec.kv(), PrevKv: prev}
	if rec.tomb {
		ev.Type = EventTypeDelete
		ev.Kv.Value = nil
	} else {
		ev.Type = EventTypePut
	}
	return ev
}

// internalPut 在当前事务内写入一个键，leaseID 为 0 表示不绑定租约。
func (e *Engine) internalPut(key, value []byte, leaseID int64) (*Event, error) {
	if len(key) == 0 {
		return nil, ErrEmptyKey
	}
	if leaseID != 0 && !e.leases.exists(leaseID) {
		return nil, ErrLeaseNotFound
	}
	rev := e.nextRev()
	before := Revision{Main: e.main - 1, Sub: math.MaxInt64}
	prev := e.prevKV(key, before)

	rec := &record{
		rev:    rev,
		key:    append([]byte(nil), key...),
		value:  append([]byte(nil), value...),
		modRev: e.main,
		lease:  leaseID,
	}
	if prev != nil {
		rec.createRev = prev.CreateRevision
		rec.version = prev.Version + 1
		if prev.Lease != 0 {
			e.leases.detach(prev.Lease, key)
		}
	} else {
		rec.createRev = e.main
		rec.version = 1
	}

	e.index.Put(key, rev)
	e.backend[rev] = rec
	if leaseID != 0 {
		e.leases.attach(leaseID, key)
	}
	return buildEvent(rec, prev), nil
}

// internalDelete 在当前事务内删除一个键，返回事件；键不存在时 ok=false。
func (e *Engine) internalDelete(key []byte) (ev *Event, ok bool) {
	before := Revision{Main: e.main - 1, Sub: math.MaxInt64}
	prev := e.prevKV(key, before)
	if prev == nil {
		return nil, false
	}
	rev := e.nextRev()
	rec := &record{
		rev:       rev,
		key:       append([]byte(nil), key...),
		createRev: 0,
		modRev:    e.main,
		version:   prev.Version,
		lease:     0,
		tomb:      true,
	}
	if err := e.index.Tombstone(key, rev); err != nil {
		return nil, false
	}
	e.backend[rev] = rec
	if prev.Lease != 0 {
		e.leases.detach(prev.Lease, key)
	}
	return buildEvent(rec, prev), true
}

// Put 写入键值；leaseID 为 0 表示不绑定租约，否则必须是已存在的租约。
func (e *Engine) Put(key, value []byte, leaseID int64) (*PutResponse, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.beginBatch()
	ev, err := e.internalPut(key, value, leaseID)
	if err != nil {
		e.rollbackBatch()
		return nil, err
	}
	e.commit([]*Event{ev})
	return &PutResponse{Header: e.headerLocked(), PrevKv: ev.PrevKv}, nil
}

// Delete 删除单个键。
func (e *Engine) Delete(key []byte) (*DeleteResponse, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.beginBatch()
	ev, ok := e.internalDelete(key)
	var events []*Event
	if ok {
		events = []*Event{ev}
	}
	e.commit(events)
	resp := &DeleteResponse{Header: e.headerLocked(), Deleted: ok}
	if ok {
		resp.PrevKv = ev.PrevKv
	}
	return resp, nil
}

// DeleteRange 删除 [key, rangeEnd) 区间；rangeEnd 为空表示仅删除 key。
func (e *Engine) DeleteRange(key, rangeEnd []byte) (*DeleteRangeResponse, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.beginBatch()
	before := Revision{Main: e.main - 1, Sub: math.MaxInt64}
	items := e.index.RangeKeys(key, rangeEnd, before)
	resp := &DeleteRangeResponse{}
	for _, item := range items {
		if ev, ok := e.internalDelete(item.key); ok {
			resp.Events = append(resp.Events, ev)
			resp.PrevKvs = append(resp.PrevKvs, ev.PrevKv)
			resp.Deleted++
		}
	}
	e.commit(resp.Events)
	resp.Header = e.headerLocked()
	return resp, nil
}

// Range 在 atRev 历史快照上查询 [key, rangeEnd)；rangeEnd 为空表示单键查询。
// atRev 传 0 表示读取最新版本。
func (e *Engine) Range(key, rangeEnd []byte, atRev int64) (*RangeResponse, error) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	if atRev == 0 {
		atRev = e.main
	}
	if e.compactMain != 0 && atRev < e.compactMain {
		return nil, ErrCompacted
	}
	if atRev > e.main {
		return nil, ErrFutureRev
	}
	bound := Revision{Main: atRev, Sub: math.MaxInt64}
	items := e.index.RangeKeys(key, rangeEnd, bound)
	resp := &RangeResponse{Header: e.headerLocked(), Count: int64(len(items))}
	for _, item := range items {
		rec := e.backend[item.mod]
		if rec == nil || rec.tomb {
			resp.Count--
			continue
		}
		resp.Kvs = append(resp.Kvs, rec.kv())
	}
	return resp, nil
}

// Compact 在线压缩到 rev：保留 <= rev 中每个未删除键的最新有效版本，
// 回收更早的历史版本与已过期墓碑，并取消所有滞后 Watcher。
func (e *Engine) Compact(rev int64) (*CompactResponse, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if rev > e.main {
		return nil, ErrFutureRev
	}
	if e.compactMain != 0 && rev < e.compactMain {
		return nil, ErrCompacted
	}
	if rev <= e.compactMain {
		return &CompactResponse{
			Header:          e.headerLocked(),
			CompactRevision: e.compactMain,
		}, nil
	}
	bound := Revision{Main: rev, Sub: math.MaxInt64}
	removed, _ := e.index.Compact(bound)
	for _, r := range removed {
		delete(e.backend, r)
	}
	e.compactMain = rev
	e.hub.cancelCompacted(rev)
	return &CompactResponse{
		Header:          e.headerLocked(),
		CompactRevision: rev,
	}, nil
}
