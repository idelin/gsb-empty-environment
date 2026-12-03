package changebuffer

import (
	"fmt"
	"math"
	"sort"
)

// Tree is the physical B+ tree index shared by the synchronous Reference and
// the Change Buffer Engine. All mutation entry points go through ApplyOp so
// that buffered merges and reference execution exercise identical page
// splitting and space-accounting code.
type Tree struct {
	spec     IndexSpec
	pageSize int
	capacity int
	disk     *Disk
	pool     *Pool

	root   PageID
	nextID PageID
	// kinds records every allocated page's kind so leaf resolution can walk
	// internal nodes without ever loading the target cold leaf.
	kinds map[PageID]PageKind
	// parents is the authoritative parent map (PageID -> parent PageID, 0 for
	// root). It is maintained across splits and is independent of page images,
	// which lets cold leaf pages be evicted without losing linkage.
	parents map[PageID]PageID

	// touched traces leaf pages modified by the latest ApplyOp/merge batch so
	// the IBUF_BITMAP can be refreshed exactly for affected pages.
	touched map[PageID]struct{}

	// Splits counts leaf/internal split events (observability and tests).
	Splits int
}

// NewTree creates an empty B+ tree with one root leaf page. capacity is the
// buffer-pool leaf cache capacity; 0 means unlimited (used by Reference).
func NewTree(spec IndexSpec, pageSize, poolCapacity int) *Tree {
	if pageSize <= PageHeaderBytes+16 {
		panic(fmt.Sprintf("changebuffer: pageSize %d is too small (must exceed %d)", pageSize, PageHeaderBytes+16))
	}
	disk := NewDisk()
	pool := NewPool(disk, poolCapacity)
	t := &Tree{
		spec:     spec,
		pageSize: pageSize,
		capacity: PageCapacity(pageSize),
		disk:     disk,
		pool:     pool,
		kinds:    make(map[PageID]PageKind),
		parents:  make(map[PageID]PageID),
		touched:  make(map[PageID]struct{}),
	}
	root := t.newLeafPage()
	t.root = root.ID
	t.parents[root.ID] = InvalidPageID
	// The initial root starts as an ordinary LRU-managed leaf so tests can
	// force it cold; once it splits, the new internal root is pinned.
	t.pool.Put(root)
	t.disk.Write(root)
	return t
}

func (t *Tree) allocID() PageID {
	t.nextID++
	return t.nextID
}

func (t *Tree) newLeafPage() *Page {
	p := &Page{
		Space:    t.spec.SpaceID,
		ID:       t.allocID(),
		Kind:     PageLeaf,
		Capacity: t.capacity,
	}
	t.kinds[p.ID] = PageLeaf
	return p
}

func (t *Tree) newInternalPage() *Page {
	p := &Page{
		Space:    t.spec.SpaceID,
		ID:       t.allocID(),
		Kind:     PageInternal,
		Capacity: t.capacity,
	}
	t.kinds[p.ID] = PageInternal
	return p
}

// ResetTouched clears the modified-page trace.
func (t *Tree) ResetTouched() { t.touched = make(map[PageID]struct{}) }

// Touched returns the sorted IDs of leaf pages touched since the last reset.
func (t *Tree) Touched() []PageID {
	out := make([]PageID, 0, len(t.touched))
	for id := range t.touched {
		if p := t.pool.Get(id); p != nil && p.IsLeaf() {
			out = append(out, id)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// Root returns the current root page id.
func (t *Tree) Root() PageID { return t.root }

// LeafIDForRID resolves the leaf page that owns rid by traversing only
// resident internal nodes. It returns the leaf PageID WITHOUT loading the
// leaf itself, which is what lets the Engine distinguish cold targets from
// resident hot pages before deciding buffer admission.
func (t *Tree) LeafIDForRID(rid RID) PageID {
	id := t.root
	for t.kinds[id] == PageInternal {
		p := t.pool.Get(id)
		if p == nil {
			loaded, err := t.pool.Load(id)
			if err != nil {
				panic(err)
			}
			p = loaded
		}
		// First separator strictly greater than rid selects the child whose
		// minimum key is that separator.
		idx := sort.Search(len(p.Keys), func(i int) bool {
			return p.Keys[i].Compare(rid) > 0
		})
		if idx >= len(p.Children) {
			idx = len(p.Children) - 1
		}
		id = p.Children[idx]
	}
	return id
}

// GetRecord performs a synchronous point lookup with no buffer merge (the
// Engine/Reference orchestrates merge/load before calling higher-level APIs).
func (t *Tree) GetRecord(rid RID) (Record, bool) {
	pid := t.LeafIDForRID(rid)
	p := t.pool.Get(pid)
	if p == nil {
		loaded, err := t.pool.Load(pid)
		if err != nil {
			return Record{}, false
		}
		p = loaded
	}
	return p.Find(rid)
}

// FindKeyRecord returns any record with the indexed Key (unique check).
func (t *Tree) FindKeyRecord(key int64) (Record, bool) {
	probe := RID{Key: key, PK: math.MinInt64}
	pid := t.LeafIDForRID(probe)
	p := t.pool.Get(pid)
	if p == nil {
		loaded, err := t.pool.Load(pid)
		if err != nil {
			return Record{}, false
		}
		p = loaded
	}
	return p.FindByKeyPrefix(key)
}

// ApplyOp applies one mutation through the canonical physical path, including
// unique enforcement and page splits. The target leaf must be resident (the
// Engine guarantees this for hot submits and for merged batches).
func (t *Tree) ApplyOp(op *Op) error {
	pid := t.LeafIDForRID(op.RID)
	p := t.pool.Get(pid)
	if p == nil {
		return fmt.Errorf("%w: target leaf %d for %s", ErrPageNotResident, pid, op.Type)
	}
	t.touched[pid] = struct{}{}

	switch op.Type {
	case OpInsert:
		if t.spec.Unique {
			if existing, ok := t.FindKeyRecord(op.RID.Key); ok && existing.RID != op.RID {
				return ErrDuplicateKey
			}
		}
		rec := Record{RID: op.RID, State: RecAlive, Payload: cloneBytes(op.Payload)}
		return t.applyInsert(p, rec)
	case OpDeleteMark:
		p.markDeleted(op.RID)
		return nil
	case OpDeletePurge:
		p.purge(op.RID)
		return nil
	default:
		return fmt.Errorf("changebuffer: unknown op type %d", op.Type)
	}
}

// applyInsert inserts rec into leaf p, splitting the page (with the new
// record included in the partition) when free space is insufficient.
func (t *Tree) applyInsert(p *Page, rec Record) error {
	if rec.Size() > t.capacity {
		return ErrRecordTooLarge
	}
	idx, exists := p.RIDInsertIndex(rec.RID)
	if exists {
		// Upsert in place; if the enlarged payload overflows, re-partition the
		// whole page (the enlarged record is already part of p.Records).
		p.Records[idx] = rec
		p.RecalcUsed()
		if p.Used <= p.Capacity {
			return nil
		}
		return t.splitBalanced(p)
	}
	if p.Free() >= rec.Size() {
		p.Records = insertRecordSlot(p.Records, idx, rec)
		p.RecalcUsed()
		return nil
	}
	return t.splitWithExtra(p, rec)
}

// splitWithExtra partitions p.Records plus the not-yet-inserted extra record
// into feasible sorted leaf groups (one group per page) and installs the whole
// new sibling chain.
func (t *Tree) splitWithExtra(p *Page, extra Record) error {
	all := make([]Record, 0, len(p.Records)+1)
	all = append(all, p.Records...)
	pos := sort.Search(len(all), func(i int) bool {
		return all[i].RID.Compare(extra.RID) >= 0
	})
	all = insertRecordSlot(all, pos, extra)
	groups := partitionLeafRecords(all, t.capacity)
	if len(groups) < 2 {
		return fmt.Errorf("%w: cannot partition leaf %d", ErrRecordTooLarge, p.ID)
	}
	return t.installLeafGroups(p, groups)
}

// splitBalanced re-partitions an already-overflowing leaf's current records
// into feasible sorted leaf groups.
func (t *Tree) splitBalanced(p *Page) error {
	groups := partitionLeafRecords(p.Records, t.capacity)
	if len(groups) < 2 {
		return fmt.Errorf("%w: cannot partition leaf %d", ErrRecordTooLarge, p.ID)
	}
	return t.installLeafGroups(p, groups)
}

// partitionLeafRecords greedily packs sorted records into contiguous groups
// whose encoded bytes fit capacity. Every individual record is assumed to fit
// capacity (callers enforce ErrRecordTooLarge). Greedy packing is always
// feasible and produces the minimum ordered page count for this layout.
func partitionLeafRecords(records []Record, capacity int) [][]Record {
	groups := make([][]Record, 0, 2)
	current := make([]Record, 0)
	currentBytes := 0
	for _, rec := range records {
		size := rec.Size()
		if len(current) > 0 && currentBytes+size > capacity {
			groups = append(groups, current)
			current = make([]Record, 0)
			currentBytes = 0
		}
		current = append(current, rec)
		currentBytes += size
	}
	if len(current) > 0 {
		groups = append(groups, current)
	}
	return groups
}

// installLeafGroups keeps groups[0] on p and installs one new leaf per
// remaining group as an ordered sibling chain, publishing each separator into
// the parent (cascading internal splits as needed).
func (t *Tree) installLeafGroups(p *Page, groups [][]Record) error {
	oldNext := p.Next
	p.Records = append([]Record(nil), groups[0]...)
	p.RecalcUsed()
	t.touched[p.ID] = struct{}{}

	previous := p
	for i := 1; i < len(groups); i++ {
		q := t.newLeafPage()
		q.Records = append([]Record(nil), groups[i]...)
		q.RecalcUsed()
		// Wire the sibling chain before caching so an LRU eviction triggered by
		// Put flushes the up-to-date link state.
		previous.Next = q.ID
		if i == len(groups)-1 {
			q.Next = oldNext
		}
		previous.RecalcUsed()
		t.disk.Write(previous)

		t.pool.Put(q)
		t.disk.Write(q)
		t.touched[q.ID] = struct{}{}
		t.Splits++

		t.linkSplit(t.parents[previous.ID], previous, q, q.Records[0].RID)
		previous = q
	}
	return nil
}

// linkSplit inserts newChild as the sibling immediately after oldChild under
// parentID, publishing separator (the minimum key of newChild). When parentID
// is 0 a new pinned internal root is created. Internal overflow cascades.
func (t *Tree) linkSplit(parentID PageID, oldChild, newChild *Page, separator RID) {
	if parentID == InvalidPageID {
		root := t.newInternalPage()
		root.Children = []PageID{oldChild.ID, newChild.ID}
		root.Keys = []RID{separator}
		root.RecalcUsed()
		t.pool.PutPinned(root)
		t.disk.Write(root)
		t.root = root.ID
		t.parents[root.ID] = InvalidPageID
		t.parents[oldChild.ID] = root.ID
		t.parents[newChild.ID] = root.ID
		oldChild.Parent = root.ID
		newChild.Parent = root.ID
		t.Splits++
		return
	}
	parent := t.pool.Get(parentID)
	if parent == nil {
		loaded, err := t.pool.Load(parentID)
		if err != nil {
			panic(err)
		}
		parent = loaded
	}
	ci := indexOfPageID(parent.Children, oldChild.ID)
	if ci < 0 {
		panic(fmt.Sprintf("changebuffer: parent %d does not contain child %d", parentID, oldChild.ID))
	}
	parent.Children = insertPageIDAt(parent.Children, ci+1, newChild.ID)
	parent.Keys = insertRIDAt(parent.Keys, ci, separator)
	parent.RecalcUsed()
	t.disk.Write(parent)
	t.parents[newChild.ID] = parentID
	newChild.Parent = parentID

	if parent.Used > parent.Capacity {
		t.splitInternal(parent)
	}
}

// splitInternal splits an overflowing internal node, promoting the middle
// separator to its parent via linkSplit.
func (t *Tree) splitInternal(p *Page) {
	childCount := len(p.Children)
	if childCount < 2 {
		return
	}
	// Choose the most balanced feasible cut by accounted bytes.
	bestCut := 1
	bestMax := math.MaxInt
	for cut := 1; cut < childCount; cut++ {
		leftUsed := len(p.Keys[:cut-1])*InternalKeyBytes + cut*InternalChildBytes
		rightKeys := len(p.Keys[cut:])
		rightUsed := rightKeys*InternalKeyBytes + (childCount-cut)*InternalChildBytes
		if m := maxInt(leftUsed, rightUsed); m < bestMax {
			bestMax = m
			bestCut = cut
		}
	}
	cut := bestCut
	promoted := p.Keys[cut-1]

	q := t.newInternalPage()
	q.Children = clonePageIDs(p.Children[cut:])
	q.Keys = cloneRIDs(p.Keys[cut:])
	p.Children = p.Children[:cut]
	p.Keys = p.Keys[:cut-1]
	p.RecalcUsed()
	q.RecalcUsed()

	t.pool.PutPinned(q)
	t.disk.Write(q)
	t.disk.Write(p)
	for _, child := range q.Children {
		t.parents[child] = q.ID
	}
	t.parents[q.ID] = t.parents[p.ID]
	q.Parent = p.Parent
	t.Splits++

	t.linkSplit(t.parents[p.ID], p, q, promoted)
}

// WalkLeaves visits every leaf record in key order via the sibling chain.
// The visitor returns false to stop early.
func (t *Tree) WalkLeaves(visit func(Record) bool) {
	id := t.root
	for {
		p := t.pool.Get(id)
		if p == nil {
			loaded, err := t.pool.Load(id)
			if err != nil {
				panic(err)
			}
			p = loaded
		}
		if p.IsLeaf() {
			id = p.ID
			break
		}
		id = p.Children[0]
	}
	for id != InvalidPageID {
		p := t.pool.Get(id)
		if p == nil {
			loaded, err := t.pool.Load(id)
			if err != nil {
				panic(err)
			}
			p = loaded
		}
		for i := range p.Records {
			if !visit(p.Records[i].Clone()) {
				return
			}
		}
		id = p.Next
	}
}

// AllRecords returns all leaf records in (Key, PK) order.
func (t *Tree) AllRecords() []Record {
	var out []Record
	t.WalkLeaves(func(r Record) bool {
		out = append(out, r)
		return true
	})
	return out
}

// LeafCount returns the number of reachable leaf pages (loading cold leaves as
// needed; callers that need merge guarantees should merge first via Engine).
func (t *Tree) LeafCount() int {
	n := 0
	id := t.root
	for {
		p := t.pool.Get(id)
		if p == nil {
			loaded, err := t.pool.Load(id)
			if err != nil {
				panic(err)
			}
			p = loaded
		}
		if p.IsLeaf() {
			id = p.ID
			break
		}
		id = p.Children[0]
	}
	for id != InvalidPageID {
		n++
		p := t.pool.Get(id)
		if p == nil {
			loaded, err := t.pool.Load(id)
			if err != nil {
				panic(err)
			}
			p = loaded
		}
		id = p.Next
	}
	return n
}
