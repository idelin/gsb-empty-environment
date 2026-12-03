package changebuffer

import "errors"

// SpaceID identifies a tablespace (the InnoDB SpaceID analogue).
type SpaceID uint32

// PageID identifies a B+ tree page inside a tablespace. PageID 0 is invalid.
type PageID uint32

// SeqNo is a global monotonic commit sequence number. It defines the strict
// commit-time ordering of change-buffer increments.
type SeqNo uint64

// InvalidPageID is the sentinel for "no page".
const InvalidPageID PageID = 0

// OpType enumerates the incremental mutations carried by the Change Buffer.
type OpType uint8

const (
	// OpInsert inserts (or upserts) a secondary-index record.
	OpInsert OpType = iota + 1
	// OpDeleteMark sets the delete-mark flag on an existing record. The record
	// keeps occupying its page until purge.
	OpDeleteMark
	// OpDeletePurge physically removes a record from its leaf page.
	OpDeletePurge
)

// String returns the stable symbolic name of the operation type.
func (t OpType) String() string {
	switch t {
	case OpInsert:
		return "Insert"
	case OpDeleteMark:
		return "DeleteMark"
	case OpDeletePurge:
		return "DeletePurge"
	default:
		return "Unknown"
	}
}

// RID is the physical identity of a secondary-index record: the indexed key
// Key plus the clustered primary key PK that InnoDB appends to every
// non-unique secondary index record to make it uniquely identifiable.
type RID struct {
	Key int64
	PK  int64
}

// Compare returns -1/0/+1 in (Key, PK) lexicographic order.
func (r RID) Compare(other RID) int {
	if r.Key < other.Key {
		return -1
	}
	if r.Key > other.Key {
		return 1
	}
	if r.PK < other.PK {
		return -1
	}
	if r.PK > other.PK {
		return 1
	}
	return 0
}

// Equal reports whether two record identities are identical.
func (r RID) Equal(other RID) bool { return r == other }

// PageKey is the (SpaceID, PageID) identity of a leaf page.
type PageKey struct {
	Space SpaceID
	Page  PageID
}

// Compare orders PageKey lexicographically by SpaceID then PageID.
func (k PageKey) Compare(other PageKey) int {
	if k.Space != other.Space {
		if k.Space < other.Space {
			return -1
		}
		return 1
	}
	if k.Page != other.Page {
		if k.Page < other.Page {
			return -1
		}
		return 1
	}
	return 0
}

// OpKey is the strict total ordering key of a buffered increment:
// (SpaceID, PageID, SeqNo). All increments for one page form a contiguous
// key range.
type OpKey struct {
	Space SpaceID
	Page  PageID
	Seq   SeqNo
}

// Compare orders OpKey lexicographically.
func (k OpKey) Compare(other OpKey) int {
	if k.Space != other.Space {
		if k.Space < other.Space {
			return -1
		}
		return 1
	}
	if k.Page != other.Page {
		if k.Page < other.Page {
			return -1
		}
		return 1
	}
	if k.Seq != other.Seq {
		if k.Seq < other.Seq {
			return -1
		}
		return 1
	}
	return 0
}

// Less reports whether k sorts before other.
func (k OpKey) Less(other OpKey) bool { return k.Compare(other) < 0 }

// Op is one Change Buffer increment.
type Op struct {
	// Key is the ordering identity. Seq is assigned by the engine; Page is
	// the target leaf page resolved through the B+ tree.
	Key OpKey
	// Type is the mutation kind.
	Type OpType
	// RID identifies the affected secondary-index record.
	RID RID
	// Payload is the optional record payload (Insert only). It is copied on
	// submission so later caller mutation cannot alias buffer state.
	Payload []byte
	// Size is the deterministic on-page encoded footprint of the record.
	Size int
}

// PageKey returns the owning leaf page key.
func (o *Op) PageKey() PageKey { return PageKey{Space: o.Key.Space, Page: o.Key.Page} }

// PageCost returns the leaf free-space bytes consumed by this operation.
// Insert consumes the encoded record footprint; Delete-Mark only flips a
// flag on an already resident record and Delete-Purge releases space.
func (o *Op) PageCost() int {
	if o.Type == OpInsert {
		return o.Size
	}
	return 0
}

// IndexSpec describes the index served by an engine or reference tree.
type IndexSpec struct {
	// SpaceID is the tablespace the index belongs to.
	SpaceID SpaceID
	// Name is a human-readable index name.
	Name string
	// Unique selects a unique secondary index. Unique indexes never use the
	// Change Buffer because duplicate-key detection requires reading the page.
	Unique bool
}

// Sentinel errors returned by the package.
var (
	// ErrClosed is returned after an engine has been closed.
	ErrClosed = errors.New("changebuffer: engine is closed")
	// ErrDuplicateKey is returned by a unique index insert that conflicts with
	// an existing key (including delete-marked records not yet purged).
	ErrDuplicateKey = errors.New("changebuffer: duplicate unique key")
	// ErrRecordTooLarge means a single record cannot fit in an empty page.
	ErrRecordTooLarge = errors.New("changebuffer: record exceeds page capacity")
	// ErrPageFull means a page has insufficient free space for an insert and
	// no split could be performed.
	ErrPageFull = errors.New("changebuffer: page is full")
	// ErrPageNotResident means a tree operation expected a resident leaf page.
	ErrPageNotResident = errors.New("changebuffer: page is not resident in buffer pool")
	// ErrInvalidConfig means an EngineConfig is unusable.
	ErrInvalidConfig = errors.New("changebuffer: invalid configuration")
)

// Physical layout constants. The exact numbers are an internal encoding
// model; tests derive boundary math from these exported helpers.
const (
	// DefaultPageSize is the InnoDB-like 16 KiB-style default; tests use
	// smaller pages to exercise water-level and split boundaries quickly.
	DefaultPageSize = 4096
	// PageHeaderBytes is the fixed per-page header reservation.
	PageHeaderBytes = 64
	// LeafRecOverhead covers RID (16 bytes), state/flags and length fields.
	LeafRecOverhead = 24
	// InternalKeyBytes is the size of a separator RID in an internal page.
	InternalKeyBytes = 16
	// InternalChildBytes is the size of a child PageID slot with alignment.
	InternalChildBytes = 8
)

// PageCapacity returns the usable bytes of a page of the given size after
// reserving the fixed page header.
func PageCapacity(pageSize int) int { return pageSize - PageHeaderBytes }

// RecordEncodedSize is the deterministic on-page footprint of a leaf record.
func RecordEncodedSize(_ RID, payload []byte) int {
	return LeafRecOverhead + len(payload)
}

// cloneBytes returns an independent copy of b (nil stays nil).
func cloneBytes(b []byte) []byte {
	if len(b) == 0 {
		return nil
	}
	out := make([]byte, len(b))
	copy(out, b)
	return out
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

func insertRIDAt(s []RID, index int, v RID) []RID {
	s = append(s, RID{})
	copy(s[index+1:], s[index:])
	s[index] = v
	return s
}

func insertPageIDAt(s []PageID, index int, v PageID) []PageID {
	s = append(s, InvalidPageID)
	copy(s[index+1:], s[index:])
	s[index] = v
	return s
}

func indexOfPageID(s []PageID, v PageID) int {
	for i, id := range s {
		if id == v {
			return i
		}
	}
	return -1
}

func cloneRIDs(s []RID) []RID {
	if len(s) == 0 {
		return nil
	}
	out := make([]RID, len(s))
	copy(out, s)
	return out
}

func clonePageIDs(s []PageID) []PageID {
	if len(s) == 0 {
		return nil
	}
	out := make([]PageID, len(s))
	copy(out, s)
	return out
}
