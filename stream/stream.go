package stream

import (
	"math"
	"sort"
	"sync"
	"time"
)

// Entry is a single stream record: its composite ID and the ordered list of
// field/value strings supplied to XADD.
type Entry struct {
	ID     ID
	Values []string
}

// TrimKind selects the trimming strategy used by XADD/XTRIM.
type TrimKind int

const (
	// TrimNone disables trimming.
	TrimNone TrimKind = iota
	// TrimMaxLen keeps at most Threshold entries (evicts the oldest).
	TrimMaxLen
	// TrimMinID evicts every entry whose ID is strictly smaller than
	// ThresholdID.
	TrimMinID
)

// TrimSpec describes an XTRIM / XADD trimming request. Build instances with
// MaxLen or MinID. A zero value means "do not trim".
type TrimSpec struct {
	Kind        TrimKind
	Threshold   int64
	ThresholdID ID
	// Approx mirrors the "~" modifier. The in-memory engine performs the same
	// eviction in both modes; when Approx is set, Limit bounds how many
	// entries a single call evicts (Limit <= 0 means unbounded).
	Approx bool
	Limit  int64
}

// MaxLen builds a MAXLEN trim spec. approx mirrors the "~" modifier.
func MaxLen(threshold int64, approx bool) TrimSpec {
	return TrimSpec{Kind: TrimMaxLen, Threshold: threshold, Approx: approx}
}

// MinID builds a MINID trim spec. approx mirrors the "~" modifier.
func MinID(threshold ID, approx bool) TrimSpec {
	return TrimSpec{Kind: TrimMinID, ThresholdID: threshold, Approx: approx}
}

// WithLimit attaches a LIMIT to an approximate trim spec and returns it.
func (t TrimSpec) WithLimit(limit int64) TrimSpec {
	t.Limit = limit
	return t
}

// AddOptions carries the optional XADD modifiers.
type AddOptions struct {
	// Trim optionally trims the stream right after the insertion.
	Trim TrimSpec
	// NoMKStream, when true and the stream does not exist yet, makes XAdd a
	// no-op returning the zero ID without creating the stream (NOMKSTREAM).
	NoMKStream bool
}

// Stream is an embedded, in-memory re-implementation of the Redis Stream data
// structure. A Stream is safe for concurrent use by multiple goroutines.
type Stream struct {
	mu sync.RWMutex

	name string

	// order keeps entry IDs sorted ascending; values holds the payloads.
	order  []ID
	values map[ID][]string

	// lastID is the greatest ID ever assigned (last-generated-id). An empty
	// stream reports hasLast == false even though 0-0 is a legal explicit ID.
	lastID  ID
	hasLast bool

	// entriesAdded is the monotonic total number of XADD insertions, used to
	// compute consumer-group lag together with maxDeletedID.
	entriesAdded int64

	// maxDeletedID tracks the greatest ID removed by XDEL/XTRIM.
	maxDeletedID  ID
	hasMaxDeleted bool

	groups map[string]*Group

	clock func() time.Time
}

// NewStream creates an empty stream using time.Now as its clock.
func NewStream() *Stream {
	return NewStreamWithClock(time.Now)
}

// NewStreamWithClock creates an empty stream driven by the supplied clock,
// which is primarily useful for deterministic tests (including simulated
// clock rollback).
func NewStreamWithClock(clock func() time.Time) *Stream {
	if clock == nil {
		clock = time.Now
	}
	return &Stream{
		values: make(map[ID][]string),
		groups: make(map[string]*Group),
		clock:  clock,
	}
}

// Name returns the optional stream name assigned by the owning Engine.
func (s *Stream) Name() string {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.name
}

func cloneStrings(in []string) []string {
	if in == nil {
		return nil
	}
	out := make([]string, len(in))
	copy(out, in)
	return out
}

// XAdd appends an entry. idArg mirrors the Redis XADD id argument: "*" for a
// fully automatic ID, "<ms>-*" for an automatic sequence under an explicit
// millisecond, or an explicit "<ms>-<seq>" ID. The returned ID is always
// strictly greater than the previous top ID.
func (s *Stream) XAdd(idArg string, vals []string, opts AddOptions) (ID, error) {
	marker, err := ParseAddID(idArg)
	if err != nil {
		return ID{}, err
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	if opts.NoMKStream && len(s.order) == 0 {
		return ID{}, ErrStreamNotFound
	}

	id, err := s.resolveAddIDLocked(marker)
	if err != nil {
		return ID{}, err
	}

	payload := make([]string, len(vals))
	copy(payload, vals)
	s.order = append(s.order, id)
	s.values[id] = payload
	s.lastID = id
	s.hasLast = true
	s.entriesAdded++

	if opts.Trim.Kind != TrimNone {
		if _, err := s.trimLocked(opts.Trim); err != nil {
			return ID{}, err
		}
	}
	return id, nil
}

// resolveAddIDLocked implements the XADD ID rules; the caller holds mu.
func (s *Stream) resolveAddIDLocked(marker addIDMarker) (ID, error) {
	switch {
	case marker.autoMs:
		// Fully automatic "*": take the current wall-clock millisecond. On a
		// clock rollback (or an equal timestamp) the millisecond is pinned to
		// the last-generated one and only the sequence advances, so the new ID
		// stays strictly greater than lastGeneratedID.
		ms := s.clock().UnixMilli()
		if s.hasLast && ms <= s.lastID.Ms {
			ms = s.lastID.Ms
		}
		seq := int64(0)
		if s.hasLast && ms == s.lastID.Ms {
			seq = s.lastID.Seq + 1
		}
		if seq < 0 || seq == math.MaxInt64 {
			return ID{}, ErrInvalidID
		}
		return ID{Ms: ms, Seq: seq}, nil

	case marker.autoSeq:
		// Partial "<ms>-*": derive the sequence from entries sharing the same
		// millisecond, then enforce strict monotonicity over the top ID.
		seq := int64(0)
		if i := s.lastIndexWithMsLocked(marker.ms); i >= 0 {
			seq = s.order[i].Seq + 1
		}
		id := ID{Ms: marker.ms, Seq: seq}
		if s.hasLast && id.Compare(s.lastID) <= 0 {
			return ID{}, ErrIDNotGreater
		}
		if seq < 0 || seq == math.MaxInt64 {
			return ID{}, ErrInvalidID
		}
		return id, nil

	default:
		// Fully explicit ID: must beat the current top ID.
		id := ID{Ms: marker.ms, Seq: marker.seq}
		if s.hasLast && id.Compare(s.lastID) <= 0 {
			return ID{}, ErrIDNotGreater
		}
		return id, nil
	}
}

// lastIndexWithMsLocked returns the index of the greatest entry whose
// millisecond equals ms, or -1 when none exists. The caller holds mu.
func (s *Stream) lastIndexWithMsLocked(ms int64) int {
	// Search the first entry strictly greater than ms, then walk back while
	// entries still share ms.
	i := sort.Search(len(s.order), func(i int) bool {
		return s.order[i].Ms > ms
	})
	i--
	if i >= 0 && s.order[i].Ms == ms {
		return i
	}
	return -1
}

// noteDeletedLocked records an evicted ID in maxDeletedEntryID. The caller
// holds mu.
func (s *Stream) noteDeletedLocked(id ID) {
	if !s.hasMaxDeleted || id.Compare(s.maxDeletedID) > 0 {
		s.maxDeletedID = id
		s.hasMaxDeleted = true
	}
}

// trimLocked evicts entries per spec and returns the number removed. The
// caller holds mu.
func (s *Stream) trimLocked(spec TrimSpec) (int64, error) {
	var removed int64
	budgeted := spec.Approx && spec.Limit > 0

	for len(s.order) > 0 {
		if budgeted && removed >= spec.Limit {
			break
		}
		switch spec.Kind {
		case TrimMaxLen:
			if int64(len(s.order)) <= spec.Threshold {
				return removed, nil
			}
		case TrimMinID:
			if s.order[0].Compare(spec.ThresholdID) >= 0 {
				return removed, nil
			}
		default:
			return removed, ErrInvalidID
		}
		id := s.order[0]
		s.noteDeletedLocked(id)
		delete(s.values, id)
		s.order = s.order[1:]
		removed++
	}
	return removed, nil
}

// XTrim evicts entries according to spec and returns how many entries were
// removed.
func (s *Stream) XTrim(spec TrimSpec) (int64, error) {
	if spec.Kind == TrimNone {
		return 0, nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.trimLocked(spec)
}

// XDel deletes the given entries and returns the number of entries actually
// removed. Pending entries of consumer groups are intentionally left intact:
// they become "ghost" PEL entries and are reclaimed lazily by XAUTOCLAIM.
func (s *Stream) XDel(ids ...ID) (int64, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	targets := make(map[ID]struct{}, len(ids))
	for _, id := range ids {
		targets[id] = struct{}{}
	}

	var removed int64
	kept := s.order[:0]
	for _, id := range s.order {
		if _, ok := targets[id]; ok {
			s.noteDeletedLocked(id)
			delete(s.values, id)
			removed++
			continue
		}
		kept = append(kept, id)
	}
	s.order = kept
	return removed, nil
}

// entryExistsLocked reports whether an entry is still present. The caller
// holds at least a read lock.
func (s *Stream) entryExistsLocked(id ID) bool {
	_, ok := s.values[id]
	return ok
}

// XRange returns entries with min <= ID <= max in ascending order. A count <= 0
// means no limit.
func (s *Stream) XRange(min, max ID, count int64) ([]Entry, error) {
	if min.Compare(max) > 0 {
		return nil, ErrInvalidID
	}
	s.mu.RLock()
	defer s.mu.RUnlock()

	start := sort.Search(len(s.order), func(i int) bool {
		return s.order[i].Compare(min) >= 0
	})
	var out []Entry
	for i := start; i < len(s.order); i++ {
		id := s.order[i]
		if id.Compare(max) > 0 {
			break
		}
		if count > 0 && int64(len(out)) >= count {
			break
		}
		out = append(out, Entry{ID: id, Values: cloneStrings(s.values[id])})
	}
	return out, nil
}

// XRevRange returns entries with max >= ID >= min in descending order. A
// count <= 0 means no limit.
func (s *Stream) XRevRange(max, min ID, count int64) ([]Entry, error) {
	if max.Compare(min) < 0 {
		return nil, ErrInvalidID
	}
	s.mu.RLock()
	defer s.mu.RUnlock()

	end := sort.Search(len(s.order), func(i int) bool {
		return s.order[i].Compare(max) > 0
	})
	var out []Entry
	for i := end - 1; i >= 0; i-- {
		id := s.order[i]
		if id.Compare(min) < 0 {
			break
		}
		if count > 0 && int64(len(out)) >= count {
			break
		}
		out = append(out, Entry{ID: id, Values: cloneStrings(s.values[id])})
	}
	return out, nil
}

// Len returns the number of entries currently stored.
func (s *Stream) Len() int64 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return int64(len(s.order))
}

// LastID returns the last-generated-id and whether the stream ever held an
// entry.
func (s *Stream) LastID() (ID, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.lastID, s.hasLast
}

// EntriesAdded returns the monotonic counter of total XADD insertions.
func (s *Stream) EntriesAdded() int64 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.entriesAdded
}

// MaxDeletedID returns the greatest ID ever removed by XDEL/XTRIM and whether
// any deletion happened.
func (s *Stream) MaxDeletedID() (ID, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.maxDeletedID, s.hasMaxDeleted
}

// StreamInfo is a point-in-time snapshot of stream metadata.
type StreamInfo struct {
	Name           string
	Length         int64
	LastID         ID
	HasLast        bool
	EntriesAdded   int64
	MaxDeletedID   ID
	HasMaxDeleted  bool
	ConsumerGroups int
	FirstEntry     *Entry
	LastEntry      *Entry
}

// Info returns a point-in-time metadata snapshot, mirroring XINFO STREAM.
func (s *Stream) Info() StreamInfo {
	s.mu.RLock()
	defer s.mu.RUnlock()

	info := StreamInfo{
		Name:           s.name,
		Length:         int64(len(s.order)),
		LastID:         s.lastID,
		HasLast:        s.hasLast,
		EntriesAdded:   s.entriesAdded,
		MaxDeletedID:   s.maxDeletedID,
		HasMaxDeleted:  s.hasMaxDeleted,
		ConsumerGroups: len(s.groups),
	}
	if len(s.order) > 0 {
		first := s.order[0]
		last := s.order[len(s.order)-1]
		info.FirstEntry = &Entry{ID: first, Values: cloneStrings(s.values[first])}
		info.LastEntry = &Entry{ID: last, Values: cloneStrings(s.values[last])}
	}
	return info
}
