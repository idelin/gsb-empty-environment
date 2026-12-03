package changebuffer

import "math"

// Reference is the fully synchronous, unbuffered oracle B+ tree. Every
// mutation is applied directly to the physical pages through the exact same
// [Tree] code path used by the buffered Engine after a merge. It is the
// differential-testing ground truth.
type Reference struct {
	spec IndexSpec
	tree *Tree
}

// NewReference creates a synchronous reference index with unlimited resident
// cache (no cold-page buffering).
func NewReference(spec IndexSpec, pageSize int) *Reference {
	return &Reference{spec: spec, tree: NewTree(spec, pageSize, 0)}
}

// Spec returns the index specification.
func (r *Reference) Spec() IndexSpec { return r.spec }

// Tree exposes the underlying physical tree (tests/inspection).
func (r *Reference) Tree() *Tree { return r.tree }

// Insert applies an insert/upsert synchronously.
func (r *Reference) Insert(rid RID, payload []byte) error {
	op := &Op{
		Key:     OpKey{Space: r.spec.SpaceID, Page: 0, Seq: 1},
		Type:    OpInsert,
		RID:     rid,
		Payload: cloneBytes(payload),
		Size:    RecordEncodedSize(rid, payload),
	}
	return r.tree.ApplyOp(op)
}

// DeleteMark applies a delete-mark synchronously.
func (r *Reference) DeleteMark(rid RID) error {
	return r.tree.ApplyOp(&Op{Key: OpKey{Space: r.spec.SpaceID}, Type: OpDeleteMark, RID: rid})
}

// DeletePurge applies a purge synchronously.
func (r *Reference) DeletePurge(rid RID) error {
	return r.tree.ApplyOp(&Op{Key: OpKey{Space: r.spec.SpaceID}, Type: OpDeletePurge, RID: rid})
}

// Get performs a synchronous point lookup.
func (r *Reference) Get(rid RID) (Record, bool) {
	return r.tree.GetRecord(rid)
}

// Scan visits the inclusive [from,to] range in key order.
func (r *Reference) Scan(from, to RID, visit func(Record) bool) error {
	pid := r.tree.LeafIDForRID(from)
	for pid != InvalidPageID {
		p := r.tree.pool.Get(pid)
		if p == nil {
			loaded, err := r.tree.pool.Load(pid)
			if err != nil {
				return err
			}
			p = loaded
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

// ScanAll returns all records in key order.
func (r *Reference) ScanAll() []Record { return r.tree.AllRecords() }

// Snapshot is an alias for ScanAll.
func (r *Reference) Snapshot() []Record { return r.tree.AllRecords() }

// ScanFull is the convenient full-range scan used by tests.
func (r *Reference) ScanFull(visit func(Record) bool) error {
	return r.Scan(RID{Key: math.MinInt64, PK: math.MinInt64},
		RID{Key: math.MaxInt64, PK: math.MaxInt64}, visit)
}

// Splits returns the number of split events.
func (r *Reference) Splits() int { return r.tree.Splits }
