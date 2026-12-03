package changebuffer

import (
	"container/list"
	"fmt"
)

// Disk is the in-memory tablespace image: PageID -> persisted page snapshot.
// Writing a page stores a deep clone so resident working copies can diverge
// freely until the next flush.
type Disk struct {
	pages map[PageID]*Page
}

// NewDisk creates an empty tablespace.
func NewDisk() *Disk { return &Disk{pages: make(map[PageID]*Page)} }

// Write persists a deep snapshot of p.
func (d *Disk) Write(p *Page) {
	if d == nil || p == nil {
		return
	}
	d.pages[p.ID] = p.Clone()
}

// Read returns a deep clone of the persisted page.
func (d *Disk) Read(id PageID) (*Page, bool) {
	p, ok := d.pages[id]
	if !ok {
		return nil, false
	}
	return p.Clone(), true
}

// Has reports whether a page image exists on disk.
func (d *Disk) Has(id PageID) bool { _, ok := d.pages[id]; return ok }

// Pool is the buffer pool. Leaf pages are cached with an LRU policy bounded
// by Capacity (0 means unlimited). Internal pages are pinned and never evicted
// because B+ tree traversal must always reach them.
type Pool struct {
	disk     *Disk
	capacity int
	resident map[PageID]*Page
	lru      *list.List // front = most recently used; values are PageID
	lruElem  map[PageID]*list.Element
	pinned   map[PageID]bool
}

// NewPool creates a buffer pool backed by disk. capacity bounds unpinned leaf
// pages; 0 disables eviction.
func NewPool(disk *Disk, capacity int) *Pool {
	return &Pool{
		disk:     disk,
		capacity: capacity,
		resident: make(map[PageID]*Page),
		lru:      list.New(),
		lruElem:  make(map[PageID]*list.Element),
		pinned:   make(map[PageID]bool),
	}
}

// Pin marks a page (typically an internal node) as non-evictable.
func (p *Pool) Pin(id PageID) { p.pinned[id] = true }

// Put installs a resident working page and tracks it in LRU unless pinned.
func (p *Pool) Put(pg *Page) {
	if pg == nil {
		return
	}
	if _, ok := p.resident[pg.ID]; ok {
		p.touch(pg.ID)
		return
	}
	p.resident[pg.ID] = pg
	if p.pinned[pg.ID] {
		return
	}
	el := p.lru.PushFront(pg.ID)
	p.lruElem[pg.ID] = el
	p.evictIfNeeded()
}

// PutPinned installs a page and pins it against eviction.
func (p *Pool) PutPinned(pg *Page) {
	if pg == nil {
		return
	}
	p.pinned[pg.ID] = true
	p.Put(pg)
}

// Get returns the resident page and marks it recently used, or nil when cold.
func (p *Pool) Get(id PageID) *Page {
	pg, ok := p.resident[id]
	if !ok {
		return nil
	}
	p.touch(id)
	return pg
}

// Load reads a page from disk into the pool (deep clone) and returns it.
func (p *Pool) Load(id PageID) (*Page, error) {
	if _, ok := p.resident[id]; ok {
		return p.Get(id), nil
	}
	pg, ok := p.disk.Read(id)
	if !ok {
		return nil, fmt.Errorf("%w: page %d missing from disk", ErrPageNotResident, id)
	}
	p.Put(pg)
	return pg, nil
}

func (p *Pool) touch(id PageID) {
	if el, ok := p.lruElem[id]; ok {
		p.lru.MoveToFront(el)
	}
}

func (p *Pool) evictIfNeeded() {
	if p.capacity <= 0 {
		return
	}
	for p.lru.Len() > p.capacity {
		back := p.lru.Back()
		if back == nil {
			return
		}
		id, _ := back.Value.(PageID)
		p.evict(id)
	}
}

// Evict flushes a resident page to disk and drops its cache entry. Pinned
// pages are not evicted.
func (p *Pool) Evict(id PageID) {
	if p.pinned[id] {
		return
	}
	p.evict(id)
}

func (p *Pool) evict(id PageID) {
	if pg, ok := p.resident[id]; ok {
		p.disk.Write(pg)
	}
	if el, ok := p.lruElem[id]; ok {
		p.lru.Remove(el)
		delete(p.lruElem, id)
	}
	delete(p.resident, id)
}

// EvictAllLeaves flushes and evicts every unpinned resident leaf. Returns the
// evicted page IDs in LRU order.
func (p *Pool) EvictAllLeaves() []PageID {
	ids := make([]PageID, 0, p.lru.Len())
	for el := p.lru.Front(); el != nil; el = el.Next() {
		id, _ := el.Value.(PageID)
		ids = append(ids, id)
	}
	for _, id := range ids {
		p.evict(id)
	}
	return ids
}

// LRUPageIDs returns current unpinned resident page IDs (most recently used
// first).
func (p *Pool) LRUPageIDs() []PageID {
	out := make([]PageID, 0, p.lru.Len())
	for el := p.lru.Front(); el != nil; el = el.Next() {
		id, _ := el.Value.(PageID)
		out = append(out, id)
	}
	return out
}

// ResidentCount returns the number of cached pages (including pinned).
func (p *Pool) ResidentCount() int { return len(p.resident) }

// IsResident reports whether id is currently cached.
func (p *Pool) IsResident(id PageID) bool { _, ok := p.resident[id]; return ok }
