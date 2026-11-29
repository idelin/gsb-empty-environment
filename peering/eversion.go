// Package peering implements a zero-dependency model of the Ceph RADOS PG
// peering state machine: PastIntervals/maybe_went_rw coverage checks,
// authoritative log election with divergent-entry trimming, per-replica
// Missing set computation, and min_size write gating.
package peering

import "fmt"

// EVersion is a (epoch, version) pair identifying a log entry or a log
// position, ordered first by epoch then by version.
type EVersion struct {
	Epoch   uint32
	Version uint32
}

// Compare returns -1, 0 or 1 depending on whether e is less than, equal to
// or greater than o.
func (e EVersion) Compare(o EVersion) int {
	if e.Epoch != o.Epoch {
		if e.Epoch < o.Epoch {
			return -1
		}
		return 1
	}
	if e.Version != o.Version {
		if e.Version < o.Version {
			return -1
		}
		return 1
	}
	return 0
}

// Less reports whether e sorts before o.
func (e EVersion) Less(o EVersion) bool { return e.Compare(o) < 0 }

// IsZero reports whether e is the zero version.
func (e EVersion) IsZero() bool { return e.Epoch == 0 && e.Version == 0 }

func (e EVersion) String() string { return fmt.Sprintf("%d'%d", e.Epoch, e.Version) }
