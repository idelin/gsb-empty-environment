package peering

import (
	"fmt"
	"strconv"
	"strings"
)

// Epoch is a cluster map epoch. Placement-group intervals and log entry
// versions are expressed in terms of epochs.
type Epoch uint64

// EpochNone is the zero epoch and marks "unknown".
const EpochNone Epoch = 0

func (e Epoch) String() string { return strconv.FormatUint(uint64(e), 10) }

// Version is a single position in a placement-group log: the epoch in which
// the operation was applied and a per-epoch sequence number. Version ordering
// is the tuple order (epoch, seq); Ceph renders it as "epoch'seq".
type Version struct {
	Epoch Epoch  `json:"epoch"`
	Seq   uint64 `json:"seq"`
}

// VersionNone is the zero version, used for "nothing has happened yet".
var VersionNone = Version{}

// IsZero reports whether the version is unset.
func (v Version) IsZero() bool { return v.Epoch == EpochNone && v.Seq == 0 }

// Compare returns -1, 0 or 1 if v is before, equal to or after o.
func (v Version) Compare(o Version) int {
	switch {
	case v.Epoch < o.Epoch:
		return -1
	case v.Epoch > o.Epoch:
		return 1
	case v.Seq < o.Seq:
		return -1
	case v.Seq > o.Seq:
		return 1
	}
	return 0
}

func (v Version) Before(o Version) bool { return v.Compare(o) < 0 }
func (v Version) After(o Version) bool  { return v.Compare(o) > 0 }
func (v Version) Equal(o Version) bool  { return v.Compare(o) == 0 }

func (v Version) String() string { return fmt.Sprintf("%d'%d", v.Epoch, v.Seq) }

// MarshalText renders a version as "epoch'seq".
func (v Version) MarshalText() ([]byte, error) { return []byte(v.String()), nil }

// MaxVersion returns the larger of a and b.
func MaxVersion(a, b Version) Version {
	if a.After(b) {
		return a
	}
	return b
}

// MinVersion returns the smaller of a and b.
func MinVersion(a, b Version) Version {
	if a.Before(b) {
		return a
	}
	return b
}

// UnmarshalText parses "epoch'seq".
func (v *Version) UnmarshalText(text []byte) error {
	s := string(text)
	epochPart, seqPart, ok := strings.Cut(s, "'")
	if !ok {
		return fmt.Errorf("peering: malformed version %q, want epoch'seq", s)
	}
	epoch, err := strconv.ParseUint(epochPart, 10, 64)
	if err != nil {
		return fmt.Errorf("peering: malformed version %q: %w", s, err)
	}
	seq, err := strconv.ParseUint(seqPart, 10, 64)
	if err != nil {
		return fmt.Errorf("peering: malformed version %q: %w", s, err)
	}
	*v = Version{Epoch: Epoch(epoch), Seq: seq}
	return nil
}
