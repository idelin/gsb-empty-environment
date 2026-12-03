package changebuffer

import (
	"errors"
	"fmt"
	"math"
	"sync"
)

// EngineConfig configures a Change Buffer engine.
type EngineConfig struct {
	// SpaceID is the tablespace id stamped on every OpKey/PageKey.
	SpaceID SpaceID
	// Name is the index name (diagnostics).
	Name string
	// Unique selects a unique index: all mutations bypass the buffer.
	Unique bool
	// PageSize is the physical page size in bytes (default 4096). Tests use
	// smaller values to exercise water marks and splits.
	PageSize int
	// PoolCapacity bounds resident LRU leaf pages. 0 defaults to 8.
	PoolCapacity int
	// Filter tunes the IBUF_BITMAP admission filter.
	Filter FilterConfig
	// HighWater is the buffered-op count at which the background cleaner runs.
	HighWater int
	// LowWater is the target buffered-op count the cleaner drains down to.
	LowWater int
}

func (c *EngineConfig) withDefaults() {
	if c.PageSize <= 0 {
		c.PageSize = DefaultPageSize
	}
	if c.PoolCapacity <= 0 {
		c.PoolCapacity = 8
	}
	if c.HighWater <= 0 {
		c.HighWater = 256
	}
	if c.LowWater < 0 {
		c.LowWater = 64
	}
	if c.LowWater >= c.HighWater {
		c.LowWater = c.HighWater / 2
	}
}

// EngineStats is a consistent counter snapshot.
type EngineStats struct {
	SubmitTotal     int64
	Buffered        int64
	HotDirect       int64
	DegradedSync    int64
	MergedOps       int64
	MergePageRounds int64
	CleanRuns       int64
	DuplicateErrors int64
	Splits          int64
	BufferOps       int
	BufferPages     int
	ResidentPages   int
}

// MergeReport describes one blocking Apply & Truncate fusion.
type MergeReport struct {
	// Pages is the number of page batches fused.
	Pages int
	// Ops is the number of raw SeqNo-ordered operations applied.
	Ops int
	// Reduced is the number of effective ops after per-RID cancellation fold.
	Reduced int
	// Canceled is Ops-Reduced, the increments folded away by cancellation.
	Canceled int
}

// CleanReport describes one background low-water scan step.
type CleanReport struct {
	Triggered    bool
	PagesMerged  int
	OpsMerged    int
	RemainingOps int
}

// Engine is the buffered secondary-index engine. All exported methods are
// safe for concurrent use; the internal mutex serializes commit order, buffer
// mutation, page merge and scan exposure.
type Engine struct {
	cfg    EngineConfig
	spec   IndexSpec
	tree   *Tree
	buf    *ChangeBuffer
	filter *Filter
	bitmap *Bitmap

	seq    SeqNo
	mu     sync.Mutex
	closed bool
	bg     *Background

	stats EngineStats
}

// NewEngine constructs an engine and its physical B+ tree, bitmap and filter.
func NewEngine(cfg EngineConfig) (*Engine, error) {
	cfg.withDefaults()
	if cfg.PageSize <= PageHeaderBytes+16 {
		return nil, fmt.Errorf("%w: pageSize=%d must be > %d", ErrInvalidConfig, cfg.PageSize, PageHeaderBytes+16)
	}
	spec := IndexSpec{SpaceID: cfg.SpaceID, Name: cfg.Name, Unique: cfg.Unique}
	bitmap := NewBitmap()
	tree := NewTree(spec, cfg.PageSize, cfg.PoolCapacity)
	engine := &Engine{
		cfg:    cfg,
		spec:   spec,
		tree:   tree,
		buf:    NewChangeBuffer(),
		filter: NewFilter(bitmap, cfg.Filter),
		bitmap: bitmap,
	}
	if root := tree.pool.Get(tree.root); root != nil {
		bitmap.Observe(root)
	}
	return engine, nil
}

// Spec returns the index specification.
func (e *Engine) Spec() IndexSpec { return e.spec }

// Bitmap exposes the IBUF_BITMAP for inspection/tooling. Callers should not
// mutate it concurrently with Engine methods.
func (e *Engine) Bitmap() *Bitmap { return e.bitmap }

// Buffer returns the underlying ChangeBuffer (mainly for tests/inspection).
func (e *Engine) Buffer() *ChangeBuffer { return e.buf }

// Stats returns a consistent snapshot of engine counters.
func (e *Engine) Stats() EngineStats {
	e.mu.Lock()
	defer e.mu.Unlock()
	s := e.stats
	s.Splits = int64(e.tree.Splits)
	s.BufferOps = e.buf.Len()
	s.BufferPages = e.buf.PageCount()
	s.ResidentPages = e.tree.pool.ResidentCount()
	return s
}

// BufferLen returns the number of unmerged buffered ops.
func (e *Engine) BufferLen() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.buf.Len()
}

// BufferPages returns the sorted page keys carrying pending increments.
func (e *Engine) BufferPages() []PageKey {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.buf.Pages()
}

// EvictPage forces a resident leaf back to disk (test/benchmark knob).
func (e *Engine) EvictPage(page PageID) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.tree.pool.Evict(page)
}

// EvictAllLeaves flushes and evicts every cached leaf, making all leaf pages
// cold. Returns the number of evicted pages.
func (e *Engine) EvictAllLeaves() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return len(e.tree.pool.EvictAllLeaves())
}

// Insert applies an insert (or upsert) for rid with payload.
func (e *Engine) Insert(rid RID, payload []byte) error {
	return e.submit(OpInsert, rid, payload)
}

// DeleteMark applies a delete-mark increment.
func (e *Engine) DeleteMark(rid RID) error {
	return e.submit(OpDeleteMark, rid, nil)
}

// DeletePurge applies a physical purge increment.
func (e *Engine) DeletePurge(rid RID) error {
	return e.submit(OpDeletePurge, rid, nil)
}

// submit is the single commit entry point. It assigns SeqNo, resolves the
// target leaf, and chooses hot direct apply, buffered append, or degraded
// synchronous read+merge+apply.
func (e *Engine) submit(typ OpType, rid RID, payload []byte) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed {
		return ErrClosed
	}
	e.stats.SubmitTotal++
	e.seq++
	op := &Op{
		Key:     OpKey{Space: e.cfg.SpaceID, Seq: e.seq},
		Type:    typ,
		RID:     rid,
		Payload: cloneBytes(payload),
		Size:    RecordEncodedSize(rid, payload),
	}
	op.Key.Page = e.tree.LeafIDForRID(rid)
	pk := op.PageKey()

	if e.tree.pool.Get(op.Key.Page) != nil {
		// Hot page: the physical leaf is already resident and consistent, so
		// apply synchronously without touching the Change Buffer.
		if err := e.applyLocked(op); err != nil {
			e.recordErrorLocked(err)
			return err
		}
		e.stats.HotDirect++
		return nil
	}

	// Cold page: ask the IBUF_BITMAP-backed filter whether buffering is safe.
	decision := e.filter.Admit(e.spec, pk, op, e.buf.PendingCost(pk))
	if !decision.Allowed {
		// Degrade: block-synchronously fuse any historical batch for the page
		// (page swap-in merge), ensure the physical page is resident, then
		// apply this op directly through the canonical path.
		e.stats.DegradedSync++
		if _, err := e.mergePageLocked(pk); err != nil {
			return err
		}
		if err := e.applyLocked(op); err != nil {
			e.recordErrorLocked(err)
			return err
		}
		return nil
	}

	e.buf.Add(op)
	e.stats.Buffered++
	return nil
}

func (e *Engine) recordErrorLocked(err error) {
	if errors.Is(err, ErrDuplicateKey) {
		e.stats.DuplicateErrors++
	}
}

// applyLocked runs one op through the shared tree path and refreshes the
// bitmap for every touched leaf. Caller holds e.mu.
func (e *Engine) applyLocked(op *Op) error {
	e.tree.ResetTouched()
	// Resolve the current leaf (a preceding merge/degrade batch may have
	// split the page) and ensure it is resident before the canonical apply.
	pid := e.tree.LeafIDForRID(op.RID)
	if e.tree.pool.Get(pid) == nil {
		if _, err := e.tree.pool.Load(pid); err != nil {
			return err
		}
	}
	if err := e.tree.ApplyOp(op); err != nil {
		return err
	}
	e.refreshBitmapLocked()
	return nil
}

func (e *Engine) refreshBitmapLocked() {
	for _, id := range e.tree.Touched() {
		if p := e.tree.pool.Get(id); p != nil && p.IsLeaf() {
			e.bitmap.Observe(p)
		}
	}
}

// ensurePageMergedLocked guarantees that pid's pending batch is fused before
// the page is exposed, and that the page is resident. Caller holds e.mu.
func (e *Engine) ensurePageMergedLocked(pk PageKey, pid PageID) error {
	if e.buf.HasPage(pk) {
		_, err := e.mergePageLocked(pk)
		return err
	}
	if e.tree.pool.Get(pid) == nil {
		_, err := e.tree.pool.Load(pid)
		return err
	}
	return nil
}

// mergePageLocked extracts the full SeqNo-ordered batch for pk and applies it
// atomically (under the engine lock) via the canonical tree path, then
// truncates the buffer group. Caller holds e.mu.
func (e *Engine) mergePageLocked(pk PageKey) (MergeReport, error) {
	ops := e.buf.ExtractPage(pk)
	if len(ops) == 0 {
		return MergeReport{}, nil
	}
	e.stats.MergePageRounds++
	// Page swap-in: load the cold physical leaf from disk before fusing. The
	// load is part of the blocking merge and completes before any op is
	// applied or the page is exposed to scanners.
	if e.tree.pool.Get(pk.Page) == nil {
		if _, err := e.tree.pool.Load(pk.Page); err != nil {
			return MergeReport{Pages: 1}, err
		}
	}
	e.tree.ResetTouched()
	for _, op := range ops {
		// Splits inside the batch can make LRU evict earlier pages; make sure
		// the op's resolved leaf is resident before the canonical apply.
		target := e.tree.LeafIDForRID(op.RID)
		if e.tree.pool.Get(target) == nil {
			if _, err := e.tree.pool.Load(target); err != nil {
				return MergeReport{Pages: 1}, err
			}
		}
		if err := e.tree.ApplyOp(op); err != nil {
			return MergeReport{Pages: 1, Ops: 0}, err
		}
		e.stats.MergedOps++
	}
	e.refreshBitmapLocked()
	reduced := len(CoalesceOps(ops))
	return MergeReport{
		Pages:    1,
		Ops:      len(ops),
		Reduced:  reduced,
		Canceled: len(ops) - reduced,
	}, nil
}

// MergePage blocks until all buffered increments for pk are fused and
// truncated. It is the explicit page-swap-in merge entry point.
func (e *Engine) MergePage(pk PageKey) (MergeReport, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed {
		return MergeReport{}, ErrClosed
	}
	return e.mergePageLocked(pk)
}

// MergeAll block-merges every buffered page group in sorted PageKey order.
func (e *Engine) MergeAll() (MergeReport, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed {
		return MergeReport{}, ErrClosed
	}
	return e.mergeAllLocked()
}

func (e *Engine) mergeAllLocked() (MergeReport, error) {
	total := MergeReport{}
	for {
		pages := e.buf.Pages()
		if len(pages) == 0 {
			break
		}
		report, err := e.mergePageLocked(pages[0])
		if err != nil {
			return total, err
		}
		total.Pages += report.Pages
		total.Ops += report.Ops
		total.Reduced += report.Reduced
		total.Canceled += report.Canceled
	}
	return total, nil
}

// Get performs a point lookup. If the target leaf is cold or has buffered
// increments, the page is swapped in and its batch is synchronously merged
// before the record is returned.
func (e *Engine) Get(rid RID) (Record, bool, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed {
		return Record{}, false, ErrClosed
	}
	pid := e.tree.LeafIDForRID(rid)
	pk := PageKey{Space: e.cfg.SpaceID, Page: pid}
	if err := e.ensurePageMergedLocked(pk, pid); err != nil {
		return Record{}, false, err
	}
	// Merge/splits may have moved the record to a sibling leaf or evicted the
	// original page; re-resolve and ensure residency before the read.
	pid = e.tree.LeafIDForRID(rid)
	p := e.tree.pool.Get(pid)
	if p == nil {
		loaded, err := e.tree.pool.Load(pid)
		if err != nil {
			return Record{}, false, err
		}
		p = loaded
	}
	if p == nil {
		return Record{}, false, fmt.Errorf("%w: leaf %d", ErrPageNotResident, pid)
	}
	rec, ok := p.Find(rid)
	return rec.Clone(), ok, nil
}

// Scan visits records with RID in the inclusive range [from, to] in key order.
// Every leaf traversed is merged before its records are exposed. The visitor
// is invoked while the engine lock is held and must not call Engine methods
// (the mutex is not re-entrant); return false to stop early.
func (e *Engine) Scan(from, to RID, visit func(Record) bool) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.scanLocked(from, to, visit)
}

func (e *Engine) scanLocked(from, to RID, visit func(Record) bool) error {
	if e.closed {
		return ErrClosed
	}
	pid := e.tree.LeafIDForRID(from)
	for pid != InvalidPageID {
		pk := PageKey{Space: e.cfg.SpaceID, Page: pid}
		if err := e.ensurePageMergedLocked(pk, pid); err != nil {
			return err
		}
		p := e.tree.pool.Get(pid)
		if p == nil {
			loaded, err := e.tree.pool.Load(pid)
			if err != nil {
				return err
			}
			p = loaded
		}
		if p == nil {
			return fmt.Errorf("%w: leaf %d", ErrPageNotResident, pid)
		}
		for i := range p.Records {
			rec := &p.Records[i]
			if rec.RID.Compare(from) < 0 {
				continue
			}
			if rec.RID.Compare(to) > 0 {
				return nil
			}
			if !visit(rec.Clone()) {
				return nil
			}
		}
		if len(p.Records) > 0 && p.LastRID().Compare(to) >= 0 {
			return nil
		}
		pid = p.Next
	}
	return nil
}

// ScanAll returns the full logical index snapshot (all states, including
// delete-marked records) after merging every buffered increment.
func (e *Engine) ScanAll() ([]Record, error) {
	if _, err := e.MergeAll(); err != nil {
		return nil, err
	}
	var out []Record
	err := e.Scan(RID{Key: math.MinInt64, PK: math.MinInt64},
		RID{Key: math.MaxInt64, PK: math.MaxInt64},
		func(r Record) bool {
			out = append(out, r)
			return true
		})
	if err != nil {
		return nil, err
	}
	return out, nil
}

// Close marks the engine closed and stops a started background cleaner.
func (e *Engine) Close() error {
	e.mu.Lock()
	bg := e.bg
	e.closed = true
	e.mu.Unlock()
	if bg != nil {
		bg.Stop()
	}
	return nil
}
