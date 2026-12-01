package stream

import (
	"encoding/binary"
	"sort"
	"sync"
)

// KVBackend is the local key-value state store backing operator state.
// It serializes every access with an internal lock; an operator takes a
// consistent deep-copy snapshot while holding the lock so the snapshot is
// atomic with respect to record processing.
type KVBackend struct {
	mu sync.RWMutex
	kv map[string][]byte
}

// NewKVBackend creates an empty key-value backend.
func NewKVBackend() *KVBackend {
	return &KVBackend{kv: make(map[string][]byte)}
}

// Get returns the value for key and whether it exists.
func (b *KVBackend) Get(key string) ([]byte, bool) {
	b.mu.RLock()
	defer b.mu.RUnlock()
	v, ok := b.kv[key]
	if !ok {
		return nil, false
	}
	out := make([]byte, len(v))
	copy(out, v)
	return out, true
}

// Set stores a copy of value under key.
func (b *KVBackend) Set(key string, value []byte) {
	b.mu.Lock()
	defer b.mu.Unlock()
	stored := make([]byte, len(value))
	copy(stored, value)
	b.kv[key] = stored
}

// Delete removes key. Deleting a missing key is a no-op.
func (b *KVBackend) Delete(key string) {
	b.mu.Lock()
	defer b.mu.Unlock()
	delete(b.kv, key)
}

// Snapshot returns an independent deep copy of the entire store.
func (b *KVBackend) Snapshot() map[string][]byte {
	b.mu.RLock()
	defer b.mu.RUnlock()
	out := make(map[string][]byte, len(b.kv))
	for k, v := range b.kv {
		cp := make([]byte, len(v))
		copy(cp, v)
		out[k] = cp
	}
	return out
}

// Restore replaces the store contents with a deep copy of snap.
func (b *KVBackend) Restore(snap map[string][]byte) {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.kv = make(map[string][]byte, len(snap))
	for k, v := range snap {
		cp := make([]byte, len(v))
		copy(cp, v)
		b.kv[k] = cp
	}
}

// Len returns the number of stored keys.
func (b *KVBackend) Len() int {
	b.mu.RLock()
	defer b.mu.RUnlock()
	return len(b.kv)
}

// PrefixSnapshot returns a deep copy of every key sharing prefix, in
// lexicographic key order. It is used to deterministically enumerate window
// state.
func (b *KVBackend) PrefixSnapshot(prefix string) []KVEntry {
	b.mu.RLock()
	defer b.mu.RUnlock()
	var out []KVEntry
	for k, v := range b.kv {
		if len(k) >= len(prefix) && k[:len(prefix)] == prefix {
			cp := make([]byte, len(v))
			copy(cp, v)
			out = append(out, KVEntry{Key: k, Value: cp})
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Key < out[j].Key })
	return out
}

// KVEntry is one ordered key/value pair returned by PrefixSnapshot.
type KVEntry struct {
	Key   string
	Value []byte
}

// encodeKey builds a collision-free composite key from hierarchical parts.
// Each part is length-prefixed so adjacent parts can never alias.
func encodeKey(parts ...string) string {
	buf := make([]byte, 0, 64)
	var lenBuf [8]byte
	for _, part := range parts {
		n := binary.PutUvarint(lenBuf[:], uint64(len(part)))
		buf = append(buf, lenBuf[:n]...)
		buf = append(buf, part...)
	}
	return string(buf)
}

// decodeKey reverses encodeKey. Malformed keys yield the parts decoded so
// far rather than panicking, since all keys are produced internally.
func decodeKey(key string) []string {
	var parts []string
	rest := []byte(key)
	for len(rest) > 0 {
		size, n := binary.Uvarint(rest)
		if n <= 0 {
			return parts
		}
		rest = rest[n:]
		if uint64(len(rest)) < size {
			return parts
		}
		parts = append(parts, string(rest[:size]))
		rest = rest[size:]
	}
	return parts
}
