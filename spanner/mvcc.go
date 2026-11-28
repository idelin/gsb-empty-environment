package spanner

import "sort"

// versionedValue is one committed version of a key.
type versionedValue struct {
	ts    int64
	value string
}

// mvccStore keeps per-key version chains in ascending timestamp order.
// It is not internally synchronized; the owning shard guards it.
type mvccStore struct {
	data map[string][]versionedValue
}

func newMVCCStore() *mvccStore {
	return &mvccStore{data: make(map[string][]versionedValue)}
}

// get returns the newest version of key committed at or before ts.
func (m *mvccStore) get(key string, ts int64) (string, bool) {
	vs := m.data[key]
	i := sort.Search(len(vs), func(i int) bool { return vs[i].ts > ts }) - 1
	if i < 0 {
		return "", false
	}
	return vs[i].value, true
}

// put installs a version of key at ts. Re-installing the same (key, ts) is
// idempotent, which makes commit replays during recovery safe.
func (m *mvccStore) put(key string, ts int64, value string) {
	vs := m.data[key]
	i := sort.Search(len(vs), func(i int) bool { return vs[i].ts >= ts })
	if i < len(vs) && vs[i].ts == ts {
		vs[i].value = value
		return
	}
	vs = append(vs, versionedValue{})
	copy(vs[i+1:], vs[i:])
	vs[i] = versionedValue{ts: ts, value: value}
	m.data[key] = vs
}
