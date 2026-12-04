package stream

import (
	"math"
	"strconv"
	"strings"
)

// ZeroID is the smallest possible stream ID, 0-0.
var ZeroID = ID{Ms: 0, Seq: 0}

// ID is a composite monotonic stream identifier of the form "<ms>-<seq>".
// Both components are non-negative 64 bit integers and ordering is
// lexicographic on (Ms, Seq).
type ID struct {
	Ms  int64
	Seq int64
}

// ParseID parses a textual stream ID such as "1526919030474-55" or "0-0".
// Partial IDs ("123" / "123-*") are rejected here; callers that need the
// XADD wildcard semantics use ParseAddID instead.
func ParseID(s string) (ID, error) {
	idx := strings.IndexByte(s, '-')
	if idx <= 0 || idx == len(s)-1 {
		return ID{}, ErrInvalidID
	}
	ms, err := strconv.ParseInt(s[:idx], 10, 64)
	if err != nil || ms < 0 {
		return ID{}, ErrInvalidID
	}
	seq, err := strconv.ParseInt(s[idx+1:], 10, 64)
	if err != nil || seq < 0 {
		return ID{}, ErrInvalidID
	}
	return ID{Ms: ms, Seq: seq}, nil
}

// String renders the ID in the canonical "<ms>-<seq>" form.
func (id ID) String() string {
	return strconv.FormatInt(id.Ms, 10) + "-" + strconv.FormatInt(id.Seq, 10)
}

// Compare returns -1, 0 or 1 when the receiver is respectively smaller than,
// equal to or greater than other.
func (id ID) Compare(other ID) int {
	switch {
	case id.Ms < other.Ms:
		return -1
	case id.Ms > other.Ms:
		return 1
	case id.Seq < other.Seq:
		return -1
	case id.Seq > other.Seq:
		return 1
	default:
		return 0
	}
}

// Less reports whether the receiver sorts before other.
func (id ID) Less(other ID) bool { return id.Compare(other) < 0 }

// Equal reports whether two IDs are identical.
func (id ID) Equal(other ID) bool { return id == other }

// predecessorID returns the ID immediately before id. For a positive seq it
// is (ms, seq-1); for seq == 0 it is (ms-1, MaxInt64), mirroring the
// start-1 cursor used by XGROUP CREATE. It must never be called on ZeroID.
func predecessorID(id ID) ID {
	if id.Seq > 0 {
		return ID{Ms: id.Ms, Seq: id.Seq - 1}
	}
	return ID{Ms: id.Ms - 1, Seq: math.MaxInt64}
}

// addIDMarker describes the three accepted XADD id spellings:
// fully automatic "*", partial "<ms>-*" and an explicit full ID.
type addIDMarker struct {
	ms      int64
	seq     int64
	autoMs  bool // "*" -> millisecond comes from the clock
	autoSeq bool // "<ms>-*" or "*" -> sequence is derived
}

// ParseAddID parses an XADD id argument. It accepts:
//   - "*"            : both components are generated;
//   - "<ms>-*"       : the millisecond is explicit, the sequence is derived;
//   - "<ms>-<seq>"   : a fully explicit ID (0-0 allowed on an empty stream).
func ParseAddID(s string) (addIDMarker, error) {
	if s == "*" {
		return addIDMarker{autoMs: true, autoSeq: true}, nil
	}
	idx := strings.IndexByte(s, '-')
	if idx <= 0 {
		return addIDMarker{}, ErrInvalidID
	}
	ms, err := strconv.ParseInt(s[:idx], 10, 64)
	if err != nil || ms < 0 {
		return addIDMarker{}, ErrInvalidID
	}
	tail := s[idx+1:]
	if tail == "*" {
		return addIDMarker{ms: ms, autoSeq: true}, nil
	}
	seq, err := strconv.ParseInt(tail, 10, 64)
	if err != nil || seq < 0 {
		return addIDMarker{}, ErrInvalidID
	}
	return addIDMarker{ms: ms, seq: seq}, nil
}
