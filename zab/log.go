package zab

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"fmt"
	"sort"
	"sync"
)

// LogBounds contains the committed-log window used by Zab synchronization.
// MinCommittedLog and MaxCommittedLog are the exact fields named by the
// synchronization decision; proposed bounds describe any retained suffix.
type LogBounds struct {
	MinCommittedLog ZXID
	MaxCommittedLog ZXID
	MinProposedLog  ZXID
	MaxProposedLog  ZXID
	LastZXID        ZXID
}

// Log is an ordered, indexed Zab transaction log. The committed prefix is
// represented by CommittedThrough; entries above it are accepted proposals that
// have not yet received a quorum commit.
type Log struct {
	mu               sync.RWMutex
	entries          []Entry
	index            map[ZXID]int
	committedThrough ZXID
}

// NewLog creates an empty transaction log.
func NewLog() *Log {
	return &Log{index: make(map[ZXID]int)}
}

// NewLogFromEntries creates a log and applies an initial committed prefix.
func NewLogFromEntries(entries []Entry, committedThrough ZXID) (*Log, error) {
	log := NewLog()
	for _, entry := range entries {
		if err := log.Append(entry); err != nil {
			return nil, err
		}
	}
	if committedThrough != InvalidZXID {
		if err := log.CommitThrough(committedThrough); err != nil {
			return nil, err
		}
	}
	return log, nil
}

// Append adds an entry in strict ZXID order. A repeated identical ZXID/payload
// is an idempotent retry; the same ZXID with another payload is a hard safety
// error.
func (l *Log) Append(entry Entry) error {
	l.mu.Lock()
	defer l.mu.Unlock()

	if !entry.ZXID.ValidTransaction() {
		return fmt.Errorf("%w: invalid transaction zxid %s", ErrInvalidArgument, entry.ZXID)
	}
	if existingIndex, ok := l.index[entry.ZXID]; ok {
		if !bytes.Equal(l.entries[existingIndex].Payload, entry.Payload) {
			return fmt.Errorf("%w at %s", ErrConflictZXID, entry.ZXID)
		}
		return nil
	}
	if count := len(l.entries); count > 0 && CompareZXID(entry.ZXID, l.entries[count-1].ZXID) <= 0 {
		return fmt.Errorf("%w: %s is not after %s", ErrNonMonotonicZXID, entry.ZXID, l.entries[count-1].ZXID)
	}

	stored := entry.Clone()
	l.index[stored.ZXID] = len(l.entries)
	l.entries = append(l.entries, stored)
	return nil
}

// CommitThrough marks the contiguous prefix ending at z as committed. Commit
// markers never move backwards.
func (l *Log) CommitThrough(z ZXID) error {
	l.mu.Lock()
	defer l.mu.Unlock()

	if z == InvalidZXID {
		return nil
	}
	if _, ok := l.index[z]; !ok {
		return fmt.Errorf("%w: commit boundary %s", ErrUnknownZXID, z)
	}
	// A duplicate or replayed COMMIT for an older contiguous boundary is
	// idempotent; the committed prefix never moves backward here. The hard
	// no-truncate-committed guard lives in Truncate.
	if CompareZXID(z, l.committedThrough) <= 0 {
		return nil
	}
	l.committedThrough = z
	return nil
}

// CommittedThrough returns the highest committed ZXID.
func (l *Log) CommittedThrough() ZXID {
	l.mu.RLock()
	defer l.mu.RUnlock()
	return l.committedThrough
}

// Len returns the number of retained entries.
func (l *Log) Len() int {
	l.mu.RLock()
	defer l.mu.RUnlock()
	return len(l.entries)
}

// Last returns the highest retained entry.
func (l *Log) Last() (Entry, bool) {
	l.mu.RLock()
	defer l.mu.RUnlock()
	if len(l.entries) == 0 {
		return Entry{}, false
	}
	return l.entries[len(l.entries)-1].Clone(), true
}

// Entry returns a defensive copy of the entry at z.
func (l *Log) Entry(z ZXID) (Entry, bool) {
	l.mu.RLock()
	defer l.mu.RUnlock()
	index, ok := l.index[z]
	if !ok {
		return Entry{}, false
	}
	return l.entries[index].Clone(), true
}

// Entries returns a deep copy of every retained entry in order.
func (l *Log) Entries() []Entry {
	l.mu.RLock()
	defer l.mu.RUnlock()
	return cloneEntries(l.entries)
}

// CommittedEntries returns a deep copy of the committed prefix.
func (l *Log) CommittedEntries() []Entry {
	l.mu.RLock()
	defer l.mu.RUnlock()
	committed := make([]Entry, 0, len(l.entries))
	for _, entry := range l.entries {
		if CompareZXID(entry.ZXID, l.committedThrough) > 0 {
			break
		}
		committed = append(committed, entry.Clone())
	}
	return committed
}

// EntriesAfter returns a deep copy of entries whose ZXID is greater than z.
func (l *Log) EntriesAfter(z ZXID) []Entry {
	l.mu.RLock()
	defer l.mu.RUnlock()
	var result []Entry
	for _, entry := range l.entries {
		if CompareZXID(entry.ZXID, z) > 0 {
			result = append(result, entry.Clone())
		}
	}
	return result
}

// Bounds returns the committed and proposed log boundaries.
func (l *Log) Bounds() LogBounds {
	l.mu.RLock()
	defer l.mu.RUnlock()

	bounds := LogBounds{}
	if len(l.entries) == 0 {
		return bounds
	}
	bounds.LastZXID = l.entries[len(l.entries)-1].ZXID
	bounds.MinProposedLog = l.entries[0].ZXID
	bounds.MaxProposedLog = bounds.LastZXID
	if l.committedThrough != InvalidZXID {
		bounds.MaxCommittedLog = l.committedThrough
		for _, entry := range l.entries {
			if CompareZXID(entry.ZXID, l.committedThrough) <= 0 {
				bounds.MinCommittedLog = entry.ZXID
				break
			}
		}
	}
	return bounds
}

// Truncate removes every entry with ZXID greater than boundary. boundary must
// identify a retained entry (or zero for an empty reset). It refuses to remove
// any part of the committed prefix.
func (l *Log) Truncate(boundary ZXID) ([]Entry, error) {
	l.mu.Lock()
	defer l.mu.Unlock()

	if boundary != InvalidZXID {
		if _, ok := l.index[boundary]; !ok {
			return nil, fmt.Errorf("%w: truncate boundary %s", ErrUnknownZXID, boundary)
		}
	}
	if l.committedThrough != InvalidZXID && CompareZXID(l.committedThrough, boundary) > 0 {
		return nil, fmt.Errorf("%w: committed prefix ends at %s; requested boundary %s", ErrTruncateCommitted, l.committedThrough, boundary)
	}

	cut := sort.Search(len(l.entries), func(i int) bool {
		return CompareZXID(l.entries[i].ZXID, boundary) > 0
	})
	removed := cloneEntries(l.entries[cut:])
	for _, entry := range l.entries[cut:] {
		delete(l.index, entry.ZXID)
	}
	l.entries = l.entries[:cut]
	return removed, nil
}

// ApplyCommitted appends already-committed synchronization entries and marks
// the final entry as the committed prefix boundary.
func (l *Log) ApplyCommitted(entries []Entry) error {
	for _, entry := range entries {
		if err := l.Append(entry); err != nil {
			return err
		}
	}
	if len(entries) > 0 {
		return l.CommitThrough(entries[len(entries)-1].ZXID)
	}
	return nil
}

// ReplaceSnapshot atomically replaces the log with a full snapshot image.
func (l *Log) ReplaceSnapshot(snapshot *Snapshot) error {
	if snapshot == nil {
		return fmt.Errorf("%w: nil snapshot", ErrInvalidSnapshot)
	}
	entries := cloneEntries(snapshot.Entries)
	index := make(map[ZXID]int, len(entries))
	for i, entry := range entries {
		if !entry.ZXID.ValidTransaction() {
			return fmt.Errorf("%w: invalid zxid %s", ErrInvalidSnapshot, entry.ZXID)
		}
		if previous, ok := index[entry.ZXID]; ok {
			if !entries[previous].Equal(entry) {
				return fmt.Errorf("%w: conflicting zxid %s", ErrInvalidSnapshot, entry.ZXID)
			}
			continue
		}
		if i > 0 && CompareZXID(entry.ZXID, entries[i-1].ZXID) <= 0 {
			return fmt.Errorf("%w: non-increasing zxid at %s", ErrInvalidSnapshot, entry.ZXID)
		}
		index[entry.ZXID] = i
	}
	if snapshot.LastZXID != InvalidZXID {
		if _, ok := index[snapshot.LastZXID]; !ok {
			return fmt.Errorf("%w: last zxid %s absent", ErrInvalidSnapshot, snapshot.LastZXID)
		}
	}

	l.mu.Lock()
	defer l.mu.Unlock()
	l.entries = entries
	l.index = index
	l.committedThrough = snapshot.LastZXID
	return nil
}

// Snapshot returns a snapshot of the committed prefix.
func (l *Log) Snapshot() *Snapshot {
	return NewSnapshot(l.CommittedThrough(), l.CommittedEntries())
}

// Fingerprint returns a stable digest of the complete retained log and its
// commit boundary.
func (l *Log) Fingerprint() [32]byte {
	l.mu.RLock()
	defer l.mu.RUnlock()
	digest := HashEntries(l.entries)
	h := sha256.New()
	_, _ = h.Write(digest[:])
	var boundary [8]byte
	binary.BigEndian.PutUint64(boundary[:], uint64(l.committedThrough))
	_, _ = h.Write(boundary[:])
	var sum [32]byte
	copy(sum[:], h.Sum(nil))
	return sum
}
