package skewjoin

import (
	"fmt"
	"hash/fnv"
	"sort"
)

// Side identifies which side of a join a row or delivery belongs to.
type Side int

const (
	SideLeft Side = iota + 1
	SideRight
)

// Row is one table row. Key is the equi-join key and Value is the opaque
// payload. ID must be unique within a side: it is the handle used by the
// routing ledger and by exact no-duplicate/no-missing verification.
type Row[K comparable, V any] struct {
	Key   K
	Value V
	ID    int64
}

// Match is one emitted equi-join pair.
type Match[K comparable, L, R any] struct {
	Left  Row[K, L]
	Right Row[K, R]
}

// Env binds the key hash function and precise wire-size functions used by the
// cost model and the routing ledger. Every size function returns the number of
// encoded bytes occupied by one value (including any framing the caller wants
// to charge); FrameBytes is added per row. Nil functions fall back to
// deterministic defaults.
type Env[K comparable, L, R any] struct {
	// Hash maps a join key to a stable 64-bit hash used for hash partitioning.
	Hash func(K) uint64
	// KeyBytes returns the encoded size of one join key.
	KeyBytes func(K) int
	// LeftBytes returns the encoded payload size of one left row.
	LeftBytes func(L) int
	// RightBytes returns the encoded payload size of one right row.
	RightBytes func(R) int
	// FrameBytes is the per-row framing/metadata overhead charged on the wire.
	FrameBytes int64
}

// NewEnv builds an Env. The hash and size callbacks may be nil, in which case
// DefaultHash and zero payload sizes are used.
func NewEnv[K comparable, L, R any](
	hash func(K) uint64,
	keyBytes func(K) int,
	leftBytes func(L) int,
	rightBytes func(R) int,
) *Env[K, L, R] {
	return &Env[K, L, R]{
		Hash:       hash,
		KeyBytes:   keyBytes,
		LeftBytes:  leftBytes,
		RightBytes: rightBytes,
	}
}

// HashKey returns the configured hash or the deterministic FNV-1a default.
func (e *Env[K, L, R]) HashKey(key K) uint64 {
	if e != nil && e.Hash != nil {
		return e.Hash(key)
	}
	return DefaultHash(key)
}

func (e *Env[K, L, R]) keySize(key K) int64 {
	if e != nil && e.KeyBytes != nil {
		return int64(e.KeyBytes(key))
	}
	return 8
}

func (e *Env[K, L, R]) leftPayloadSize(value L) int64 {
	if e != nil && e.LeftBytes != nil {
		return int64(e.LeftBytes(value))
	}
	return 0
}

func (e *Env[K, L, R]) rightPayloadSize(value R) int64 {
	if e != nil && e.RightBytes != nil {
		return int64(e.RightBytes(value))
	}
	return 0
}

// LeftRowBytes is the exact modeled wire size of one left row.
func (e *Env[K, L, R]) LeftRowBytes(row Row[K, L]) int64 {
	return e.keySize(row.Key) + e.leftPayloadSize(row.Value) + e.frame()
}

// RightRowBytes is the exact modeled wire size of one right row.
func (e *Env[K, L, R]) RightRowBytes(row Row[K, R]) int64 {
	return e.keySize(row.Key) + e.rightPayloadSize(row.Value) + e.frame()
}

func (e *Env[K, L, R]) frame() int64 {
	if e == nil {
		return 0
	}
	return e.FrameBytes
}

// DefaultHash is a deterministic FNV-1a 64-bit hash over the fmt %#v
// representation of the key. It is stable within and across processes for
// the same comparable key value.
func DefaultHash[K comparable](key K) uint64 {
	h := fnv.New64a()
	fmt.Fprintf(h, "%#v", key)
	return h.Sum64()
}

// FNVString is a convenience hash for string keys.
func FNVString(s string) uint64 {
	h := fnv.New64a()
	_, _ = h.Write([]byte(s))
	return h.Sum64()
}

// KeyString gives a deterministic, sortable textual identity for a key.
func KeyString[K comparable](key K) string {
	return fmt.Sprintf("%#v", key)
}

// Pair is the identity of one join match: the unique row IDs on each side.
type Pair struct {
	LeftID  int64
	RightID int64
}

// CanonicalPairs extracts match identities and returns them sorted by
// (LeftID, RightID).
func CanonicalPairs[K comparable, L, R any](matches []Match[K, L, R]) []Pair {
	pairs := make([]Pair, len(matches))
	for i, m := range matches {
		pairs[i] = Pair{LeftID: m.Left.ID, RightID: m.Right.ID}
	}
	sort.Slice(pairs, func(i, j int) bool {
		if pairs[i].LeftID != pairs[j].LeftID {
			return pairs[i].LeftID < pairs[j].LeftID
		}
		return pairs[i].RightID < pairs[j].RightID
	})
	return pairs
}

// PairMultisetEqual reports whether two match sets contain exactly the same
// (left row ID, right row ID) pairs with the same multiplicities. It is the
// zero-error oracle used by the conformance tests.
func PairMultisetEqual[K comparable, L, R any](a, b []Match[K, L, R]) bool {
	pa := CanonicalPairs(a)
	pb := CanonicalPairs(b)
	if len(pa) != len(pb) {
		return false
	}
	for i := range pa {
		if pa[i] != pb[i] {
			return false
		}
	}
	return true
}

// sortMatchesByID sorts matches in place by (Left.ID, Right.ID).
func sortMatchesByID[K comparable, L, R any](matches []Match[K, L, R]) {
	sort.Slice(matches, func(i, j int) bool {
		li, lj := matches[i].Left.ID, matches[j].Left.ID
		if li != lj {
			return li < lj
		}
		return matches[i].Right.ID < matches[j].Right.ID
	})
}
