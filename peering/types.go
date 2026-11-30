package peering

import (
	"fmt"
	"strings"
)

// OSDID identifies an object storage daemon.
type OSDID int

func (o OSDID) String() string { return fmt.Sprintf("osd.%d", int(o)) }

// OpType is the kind of mutation recorded in the PG log.
type OpType uint8

const (
	OpUnknown OpType = iota
	// OpWrite creates or overwrites an object.
	OpWrite
	// OpDelete removes an object.
	OpDelete
)

func (o OpType) String() string {
	switch o {
	case OpWrite:
		return "write"
	case OpDelete:
		return "delete"
	}
	return "unknown"
}

func (o OpType) MarshalText() ([]byte, error) { return []byte(o.String()), nil }

func (o *OpType) UnmarshalText(text []byte) error {
	switch strings.ToLower(string(text)) {
	case "write":
		*o = OpWrite
	case "delete":
		*o = OpDelete
	case "unknown", "":
		*o = OpUnknown
	default:
		return fmt.Errorf("peering: unknown operation type %q", string(text))
	}
	return nil
}

// LogEntry is one ordered operation in a placement-group log.
//
// PriorVersion is the version of the object immediately before this operation
// (nil when the object did not exist). It is what a rollback restores when the
// entry turns out to be divergent.
type LogEntry struct {
	Version      Version  `json:"version"`
	Object       string   `json:"object"`
	Op           OpType   `json:"op"`
	PriorVersion *Version `json:"prior_version,omitempty"`
}

// SameAs reports whether two entries carry the same effect at the same
// version. Two replicas holding different effects at one version have
// diverged.
func (e LogEntry) SameAs(o LogEntry) bool {
	if e.Version != o.Version || e.Object != o.Object || e.Op != o.Op {
		return false
	}
	if (e.PriorVersion == nil) != (o.PriorVersion == nil) {
		return false
	}
	if e.PriorVersion != nil && *e.PriorVersion != *o.PriorVersion {
		return false
	}
	return true
}

func (e LogEntry) String() string {
	prior := "nil"
	if e.PriorVersion != nil {
		prior = e.PriorVersion.String()
	}
	return fmt.Sprintf("%s %s %q (prior %s)", e.Version, e.Op, e.Object, prior)
}

// PgInfo is the self-reported state of one placement group on one OSD.
//
//   - LastUpdate:       highest version applied to this OSD's log
//   - LastComplete:     highest version for which every object is fully
//     replicated on the acting set (the stable prefix)
//   - LogTail:          oldest version still retained in the log; everything
//     older has been trimmed and is therefore part of the
//     stable prefix
//   - LastEpochStarted: the epoch in which this OSD last activated the PG
type PgInfo struct {
	LastUpdate       Version `json:"last_update"`
	LastComplete     Version `json:"last_complete"`
	LogTail          Version `json:"log_tail"`
	LastEpochStarted Epoch   `json:"last_epoch_started"`
}

// StableAt reports whether v belongs to the fully replicated prefix.
func (i PgInfo) StableAt(v Version) bool { return !v.After(i.LastComplete) }

// Interval is one past acting-set interval, covering epochs [Start, End).
//
// MaybeWentRW records whether the PG could have satisfied rw_interval while
// this interval was in effect, i.e. whether clients may have been told that a
// write was committed. Only those intervals can hold acknowledged writes that
// later peering must not lose.
type Interval struct {
	Start       Epoch   `json:"start"`
	End         Epoch   `json:"end"`
	Acting      []OSDID `json:"acting"`
	MaybeWentRW bool    `json:"maybe_went_rw"`
}

func (iv Interval) String() string {
	acting := make([]string, len(iv.Acting))
	for i, o := range iv.Acting {
		acting[i] = o.String()
	}
	tag := "ro"
	if iv.MaybeWentRW {
		tag = "rw?"
	}
	return fmt.Sprintf("[%d,%d) %s {%s}", iv.Start, iv.End, tag, strings.Join(acting, ","))
}

// Input is one peering round: the epoch being peered, the cluster-map view of
// the PG, and everything the reachable OSDs have reported.
type Input struct {
	// Epoch is the epoch currently being peered.
	Epoch Epoch
	// Up is the current up set (acting must be a subset of it).
	Up []OSDID
	// Acting is the acting set that will serve this PG in Epoch.
	Acting []OSDID
	// MinSize is the number of replicas that must have acknowledged a write
	// before it counts as committed.
	MinSize int
	// PastIntervals is the ordered (ascending) history of acting sets.
	PastIntervals []Interval
	// Infos holds the pg_info reported by every *reachable* OSD.
	Infos map[OSDID]PgInfo
	// Logs holds the ordered operation log of every reachable OSD that has
	// one. Missing entries mean "empty log".
	Logs map[OSDID][]LogEntry
}
