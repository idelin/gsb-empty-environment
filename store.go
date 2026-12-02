package mirror

import (
	"bytes"
	"sort"
)

type objectStore struct {
	objects map[ObjectID]*objectExtents
}

type objectExtents struct {
	extents map[uint64][]byte
}

func newObjectStore() *objectStore {
	return &objectStore{objects: make(map[ObjectID]*objectExtents)}
}

func (s *objectStore) clone() *objectStore {
	out := newObjectStore()
	for id, obj := range s.objects {
		dst := &objectExtents{extents: make(map[uint64][]byte, len(obj.extents))}
		for off, data := range obj.extents {
			dst.extents[off] = append([]byte(nil), data...)
		}
		out.objects[id] = dst
	}
	return out
}

func (s *objectStore) apply(writes []BlockWrite) {
	for _, w := range writes {
		if len(w.Data) == 0 {
			continue
		}
		obj := s.objects[w.ObjectID]
		if obj == nil {
			obj = &objectExtents{extents: make(map[uint64][]byte)}
			s.objects[w.ObjectID] = obj
		}
		obj.extents[w.Offset] = append([]byte(nil), w.Data...)
	}
}

func (s *objectStore) applyDelta(d BlockDelta) {
	if d.Delete {
		obj := s.objects[d.ObjectID]
		if obj != nil {
			delete(obj.extents, d.Offset)
			if len(obj.extents) == 0 {
				delete(s.objects, d.ObjectID)
			}
		}
		return
	}
	s.apply([]BlockWrite{{ObjectID: d.ObjectID, Offset: d.Offset, Data: d.Data}})
}

func (s *objectStore) read(id ObjectID, offset, length uint64) []byte {
	obj := s.objects[id]
	if obj == nil || length == 0 {
		return nil
	}
	out := make([]byte, length)
	starts := make([]uint64, 0, len(obj.extents))
	for start := range obj.extents {
		starts = append(starts, start)
	}
	sort.Slice(starts, func(i, j int) bool { return starts[i] < starts[j] })
	for _, start := range starts {
		data := obj.extents[start]
		end := start + uint64(len(data))
		if end <= offset || start >= offset+length {
			continue
		}
		from := start
		if from < offset {
			from = offset
		}
		to := end
		if to > offset+length {
			to = offset + length
		}
		copy(out[from-offset:to-offset], data[from-start:to-start])
	}
	return out
}

func (s *objectStore) objectSnapshot(id ObjectID) map[uint64][]byte {
	obj := s.objects[id]
	if obj == nil {
		return nil
	}
	out := make(map[uint64][]byte, len(obj.extents))
	for off, data := range obj.extents {
		out[off] = append([]byte(nil), data...)
	}
	return out
}

func (s *objectStore) allObjectIDs() []ObjectID {
	out := make([]ObjectID, 0, len(s.objects))
	for id := range s.objects {
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

func (s *objectStore) equals(other *objectStore) bool {
	if len(s.objects) != len(other.objects) {
		return false
	}
	for id, obj := range s.objects {
		otherObj := other.objects[id]
		if otherObj == nil || len(obj.extents) != len(otherObj.extents) {
			return false
		}
		for off, data := range obj.extents {
			otherData, ok := otherObj.extents[off]
			if !ok || !bytes.Equal(data, otherData) {
				return false
			}
		}
	}
	return true
}

// diffStores returns the minimal set of exact-offset deltas that turns dst
// into src. The result is deterministic: object IDs and offsets are sorted.
func diffStores(src, dst *objectStore) []BlockDelta {
	ids := make(map[ObjectID]struct{}, len(src.objects)+len(dst.objects))
	for id := range src.objects {
		ids[id] = struct{}{}
	}
	for id := range dst.objects {
		ids[id] = struct{}{}
	}
	sortedIDs := make([]ObjectID, 0, len(ids))
	for id := range ids {
		sortedIDs = append(sortedIDs, id)
	}
	sort.Slice(sortedIDs, func(i, j int) bool { return sortedIDs[i] < sortedIDs[j] })

	var out []BlockDelta
	for _, id := range sortedIDs {
		srcObj := src.objects[id]
		dstObj := dst.objects[id]
		offsets := make(map[uint64]struct{})
		if srcObj != nil {
			for off := range srcObj.extents {
				offsets[off] = struct{}{}
			}
		}
		if dstObj != nil {
			for off := range dstObj.extents {
				offsets[off] = struct{}{}
			}
		}
		sortedOffsets := make([]uint64, 0, len(offsets))
		for off := range offsets {
			sortedOffsets = append(sortedOffsets, off)
		}
		sort.Slice(sortedOffsets, func(i, j int) bool { return sortedOffsets[i] < sortedOffsets[j] })
		for _, off := range sortedOffsets {
			var srcData, dstData []byte
			var srcOK, dstOK bool
			if srcObj != nil {
				srcData, srcOK = srcObj.extents[off]
			}
			if dstObj != nil {
				dstData, dstOK = dstObj.extents[off]
			}
			if srcOK && dstOK && bytes.Equal(srcData, dstData) {
				continue
			}
			if !srcOK {
				out = append(out, BlockDelta{ObjectID: id, Offset: off, Delete: true})
				continue
			}
			out = append(out, BlockDelta{
				ObjectID: id,
				Offset:   off,
				Data:     append([]byte(nil), srcData...),
			})
		}
	}
	return out
}

func (s *objectStore) size(id ObjectID) uint64 {
	obj := s.objects[id]
	if obj == nil {
		return 0
	}
	var max uint64
	for off, data := range obj.extents {
		if end := off + uint64(len(data)); end > max {
			max = end
		}
	}
	return max
}
