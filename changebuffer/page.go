package changebuffer

import "sort"

// PageKind distinguishes leaf and internal B+ tree pages.
type PageKind uint8

const (
	// PageLeaf stores sorted index records and a Next sibling link.
	PageLeaf PageKind = 0
	// PageInternal stores separator RIDs and child PageIDs.
	PageInternal PageKind = 1
)

// RecState is the delete-mark state of a leaf record.
type RecState uint8

const (
	// RecAlive is a visible, non-deleted record.
	RecAlive RecState = 0
	// RecDeleted carries the delete-mark flag; it is invisible to scans and
	// still consumes page space until OpDeletePurge removes it.
	RecDeleted RecState = 1
)

// String returns "alive" or "deleted".
func (s RecState) String() string {
	if s == RecDeleted {
		return "deleted"
	}
	return "alive"
}

// Record is one physical secondary-index record.
type Record struct {
	RID     RID
	State   RecState
	Payload []byte
}

// Size returns the encoded on-page footprint.
func (r Record) Size() int { return RecordEncodedSize(r.RID, r.Payload) }

// Clone returns an independent copy including the payload.
func (r Record) Clone() Record {
	r.Payload = cloneBytes(r.Payload)
	return r
}

// Page is an in-memory working copy (or on-disk image clone) of a B+ tree
// page. Leaf pages own sorted Records; internal pages own Keys/Children.
type Page struct {
	Space    SpaceID
	ID       PageID
	Kind     PageKind
	Parent   PageID
	Next     PageID // leaf sibling chain
	Capacity int
	Used     int

	// Leaf content, sorted by RID.
	Records []Record

	// Internal content: len(Children) == len(Keys)+1. Keys[i] is the minimum
	// RID of Children[i+1].
	Keys     []RID
	Children []PageID
}

// IsLeaf reports whether this is a leaf page.
func (p *Page) IsLeaf() bool { return p.Kind == PageLeaf }

// Free returns the remaining usable bytes.
func (p *Page) Free() int { return p.Capacity - p.Used }

// Clone returns a deep copy of the page (used for disk images and snapshots).
func (p *Page) Clone() *Page {
	if p == nil {
		return nil
	}
	cp := *p
	cp.Records = make([]Record, len(p.Records))
	for i, r := range p.Records {
		cp.Records[i] = r.Clone()
	}
	cp.Keys = cloneRIDs(p.Keys)
	cp.Children = clonePageIDs(p.Children)
	return &cp
}

// RecalcUsed recomputes the accounted used bytes from current content.
func (p *Page) RecalcUsed() {
	if p.Kind == PageLeaf {
		used := 0
		for i := range p.Records {
			used += p.Records[i].Size()
		}
		p.Used = used
		return
	}
	p.Used = len(p.Keys)*InternalKeyBytes + len(p.Children)*InternalChildBytes
}

// RIDInsertIndex returns the sorted insertion position for rid and whether an
// equal RID already exists.
func (p *Page) RIDInsertIndex(rid RID) (int, bool) {
	idx := sort.Search(len(p.Records), func(i int) bool {
		return p.Records[i].RID.Compare(rid) >= 0
	})
	exists := idx < len(p.Records) && p.Records[idx].RID.Equal(rid)
	return idx, exists
}

// Find returns the record with the exact RID.
func (p *Page) Find(rid RID) (Record, bool) {
	idx, exists := p.RIDInsertIndex(rid)
	if !exists {
		return Record{}, false
	}
	return p.Records[idx].Clone(), true
}

// FindByKeyPrefix returns the first record whose indexed Key equals key.
// Used by unique-index duplicate checks.
func (p *Page) FindByKeyPrefix(key int64) (Record, bool) {
	idx := sort.Search(len(p.Records), func(i int) bool {
		return p.Records[i].RID.Key >= key
	})
	if idx < len(p.Records) && p.Records[idx].RID.Key == key {
		return p.Records[idx].Clone(), true
	}
	return Record{}, false
}

// LastRID returns the greatest RID on the leaf.
func (p *Page) LastRID() RID {
	if len(p.Records) == 0 {
		return RID{}
	}
	return p.Records[len(p.Records)-1].RID
}

// insertRecord inserts a new record or upserts an existing RID. When the
// page lacks space for a genuinely new/larger record it returns ErrPageFull
// without mutating the page.
func (p *Page) insertRecord(rec Record) error {
	idx, exists := p.RIDInsertIndex(rec.RID)
	if exists {
		old := p.Records[idx]
		if rec.Size() > old.Size() && p.Free() < rec.Size()-old.Size() {
			return ErrPageFull
		}
		p.Records[idx] = rec
		p.RecalcUsed()
		return nil
	}
	if p.Free() < rec.Size() {
		return ErrPageFull
	}
	p.Records = insertRecordSlot(p.Records, idx, rec)
	p.RecalcUsed()
	return nil
}

// markDeleted sets the delete-mark flag on rid. It returns true when a record
// was found (already-deleted records are idempotent).
func (p *Page) markDeleted(rid RID) bool {
	idx, exists := p.RIDInsertIndex(rid)
	if !exists {
		return false
	}
	p.Records[idx].State = RecDeleted
	return true
}

// purge removes rid physically and reclaims its space. Returns true when a
// record was removed.
func (p *Page) purge(rid RID) bool {
	idx, exists := p.RIDInsertIndex(rid)
	if !exists {
		return false
	}
	p.Records = append(p.Records[:idx], p.Records[idx+1:]...)
	p.RecalcUsed()
	return true
}

func insertRecordSlot(records []Record, index int, rec Record) []Record {
	records = append(records, Record{})
	copy(records[index+1:], records[index:])
	records[index] = rec
	return records
}
