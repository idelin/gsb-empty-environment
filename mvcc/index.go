package mvcc

import (
	"bytes"
	"sort"
)

// noPrefixEnd is the range end that selects every key at or after the start
// key, mirroring etcd's "\x00" convention.
var noPrefixEnd = []byte{0x00}

// GetPrefixRangeEnd returns the range end that selects exactly the given
// prefix when used as [key, rangeEnd).
func GetPrefixRangeEnd(prefix []byte) []byte {
	if len(prefix) == 0 {
		return noPrefixEnd
	}
	end := make([]byte, len(prefix))
	copy(end, prefix)
	for i := len(end) - 1; i >= 0; i-- {
		if end[i] < 0xff {
			end[i]++
			return end[:i+1]
		}
	}
	return noPrefixEnd
}

func isAllKeys(end []byte) bool { return len(end) == 1 && end[0] == 0x00 }

// treeIndex maps sorted keys to their keyIndex.
type treeIndex struct {
	keys  [][]byte
	items map[string]*keyIndex
}

func newTreeIndex() *treeIndex {
	return &treeIndex{items: make(map[string]*keyIndex)}
}

func (t *treeIndex) KeyIndex(key []byte) *keyIndex { return t.items[string(key)] }

func (t *treeIndex) getOrCreate(key []byte) *keyIndex {
	if ki, ok := t.items[string(key)]; ok {
		return ki
	}
	ki := &keyIndex{key: append([]byte(nil), key...)}
	i := sort.Search(len(t.keys), func(i int) bool { return bytes.Compare(t.keys[i], key) >= 0 })
	t.keys = append(t.keys, nil)
	copy(t.keys[i+1:], t.keys[i:])
	t.keys[i] = append([]byte(nil), key...)
	t.items[string(key)] = ki
	return ki
}

// Put records a write of key at rev and returns the created revision and
// version of the (possibly new) generation.
func (t *treeIndex) Put(key []byte, rev Revision) (created Revision, ver int64) {
	ki := t.getOrCreate(key)
	ki.put(rev.Main, rev.Sub)
	g := ki.generations[len(ki.generations)-1]
	return g.created, g.ver
}

func (t *treeIndex) Tombstone(key []byte, rev Revision) error {
	ki := t.items[string(key)]
	if ki == nil {
		return ErrRevisionNotFound
	}
	return ki.tombstone(rev.Main, rev.Sub)
}

// visit calls f for every keyIndex in [key, end). An empty end selects the
// single key; end == "\x00" selects every key at or after key.
func (t *treeIndex) visit(key, end []byte, f func(ki *keyIndex)) {
	if len(end) == 0 {
		if ki := t.items[string(key)]; ki != nil {
			f(ki)
		}
		return
	}
	start := sort.Search(len(t.keys), func(i int) bool { return bytes.Compare(t.keys[i], key) >= 0 })
	all := isAllKeys(end)
	for i := start; i < len(t.keys); i++ {
		if !all && bytes.Compare(t.keys[i], end) >= 0 {
			break
		}
		f(t.items[string(t.keys[i])])
	}
}

func (t *treeIndex) Compact(rev int64, available map[Revision]struct{}) {
	for _, ki := range t.items {
		ki.compact(rev, available)
	}
}
