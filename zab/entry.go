package zab

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
)

// Entry is one replicated Zab transaction record. Payload is the opaque,
// deterministic transaction bytes; equal ZXIDs must carry equal payloads.
type Entry struct {
	ZXID    ZXID
	Payload []byte
}

// Clone returns a deep copy so callers cannot mutate log-owned payload bytes.
func (e Entry) Clone() Entry {
	return Entry{ZXID: e.ZXID, Payload: cloneBytes(e.Payload)}
}

// Equal reports whether two entries have the same ZXID and payload.
func (e Entry) Equal(other Entry) bool {
	return e.ZXID == other.ZXID && bytes.Equal(e.Payload, other.Payload)
}

// Hash returns a domain-separated SHA-256 fingerprint of one entry.
func (e Entry) Hash() [32]byte {
	h := sha256.New()
	var encoded [8]byte
	binary.BigEndian.PutUint64(encoded[:], uint64(e.ZXID))
	_, _ = h.Write(encoded[:])
	var length [4]byte
	binary.BigEndian.PutUint32(length[:], uint32(len(e.Payload)))
	_, _ = h.Write(length[:])
	_, _ = h.Write(e.Payload)
	var sum [32]byte
	copy(sum[:], h.Sum(nil))
	return sum
}

// HashEntries chains entry fingerprints into one log digest. It detects any
// ZXID, ordering, or payload disagreement.
func HashEntries(entries []Entry) [32]byte {
	h := sha256.New()
	var count [8]byte
	binary.BigEndian.PutUint64(count[:], uint64(len(entries)))
	_, _ = h.Write(count[:])
	for _, entry := range entries {
		digest := entry.Hash()
		_, _ = h.Write(digest[:])
	}
	var sum [32]byte
	copy(sum[:], h.Sum(nil))
	return sum
}

// Snapshot is a complete recovery image at LastZXID. In this log-focused
// implementation it contains the committed transaction prefix; a metadata
// service may instead supply an encoded data-tree image with the same boundary.
type Snapshot struct {
	LastZXID ZXID
	Entries  []Entry
	Digest   [32]byte
}

// NewSnapshot builds a snapshot and computes its digest.
func NewSnapshot(last ZXID, entries []Entry) *Snapshot {
	cloned := cloneEntries(entries)
	return &Snapshot{
		LastZXID: last,
		Entries:  cloned,
		Digest:   HashEntries(cloned),
	}
}

// Clone returns a deep copy of the snapshot.
func (s *Snapshot) Clone() *Snapshot {
	if s == nil {
		return nil
	}
	return &Snapshot{
		LastZXID: s.LastZXID,
		Entries:  cloneEntries(s.Entries),
		Digest:   s.Digest,
	}
}
