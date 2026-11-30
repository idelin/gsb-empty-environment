package peering

import (
	"fmt"
	"sort"
)

// RecoveryMode says how a replica catches up with the authoritative log.
type RecoveryMode uint8

const (
	// ModeUnknown is the zero value and never appears in a result.
	ModeUnknown RecoveryMode = iota
	// ModeUpToDate means the replica already matches the authority.
	ModeUpToDate
	// ModeLogRecovery means the replica can be repaired by replaying log
	// entries: roll the divergent tail back, then pull the missing versions.
	ModeLogRecovery
	// ModeBackfill means the authority's log no longer reaches back to the
	// replica's last_update, so nothing can be replayed and the whole PG
	// range has to be re-replicated.
	ModeBackfill
)

func (m RecoveryMode) String() string {
	switch m {
	case ModeUpToDate:
		return "up-to-date"
	case ModeLogRecovery:
		return "log-recovery"
	case ModeBackfill:
		return "backfill"
	}
	return "unknown"
}

func (m RecoveryMode) MarshalText() ([]byte, error) { return []byte(m.String()), nil }

func (m *RecoveryMode) UnmarshalText(text []byte) error {
	switch string(text) {
	case "up-to-date":
		*m = ModeUpToDate
	case "log-recovery":
		*m = ModeLogRecovery
	case "backfill":
		*m = ModeBackfill
	case "unknown", "":
		*m = ModeUnknown
	default:
		return fmt.Errorf("peering: unknown recovery mode %q", string(text))
	}
	return nil
}

// DivergentEntry is an entry the replica holds at a version where it does not
// match the authority. It must be rolled back (and, when AuthEntry is set, the
// authoritative effect re-applied).
type DivergentEntry struct {
	Entry     LogEntry  `json:"entry"`
	AuthEntry *LogEntry `json:"auth_entry,omitempty"`
}

// ObjectRollback is the object-level consequence of a divergent suffix: the
// object must be restored to RestoreTo, or removed when RestoreTo is nil.
type ObjectRollback struct {
	Object      string   `json:"object"`
	FromVersion Version  `json:"from_version"`
	RestoreTo   *Version `json:"restore_to,omitempty"`
	// Repull is set when the authority holds a different effect for the same
	// object, so the rollback must be followed by a pull.
	Repull bool `json:"repull"`
}

// MissingObject is one object revision the replica has to fetch from the
// authority.
type MissingObject struct {
	Object  string  `json:"object"`
	Version Version `json:"version"`
	Op      OpType  `json:"op"`
}

// ReplicaPlan is the complete repair recipe for one acting replica.
type ReplicaPlan struct {
	OSD             OSDID            `json:"osd"`
	Info            PgInfo           `json:"info"`
	Mode            RecoveryMode     `json:"mode"`
	Reason          string           `json:"reason"`
	DivergencePoint *Version         `json:"divergence_point,omitempty"`
	Divergent       []DivergentEntry `json:"divergent,omitempty"`
	Rollbacks       []ObjectRollback `json:"rollbacks,omitempty"`
	Missing         []MissingObject  `json:"missing,omitempty"`
	Warnings        []string         `json:"warnings,omitempty"`
}

// planReplica compares a replica's log against the authority, newest version
// first, and derives the exact rollback and pull sets.
//
// The divergence point is the newest version both logs carry identically. Logs
// are append-only, so everything above that point on either side is a different
// branch: what the replica has above it and the authority does not hold
// identically is divergent (it must be rolled back), and what the authority has
// that the replica lacks or holds differently is missing (it must be pulled).
// Entries the authority has already trimmed are treated as part of its stable
// prefix, so a replica that still holds them is not asked to roll them back.
func planReplica(auth, rep *candidate) ReplicaPlan {
	p := ReplicaPlan{OSD: rep.osd, Info: rep.info, Mode: ModeUpToDate}

	backfill := auth.info.LogTail.After(rep.info.LastUpdate)
	if backfill {
		p.Mode = ModeBackfill
		p.Reason = fmt.Sprintf(
			"authoritative log_tail %s is newer than replica last_update %s, so the gap cannot be replayed",
			auth.info.LogTail, rep.info.LastUpdate)
	}

	lo := MaxVersion(auth.info.LogTail, rep.info.LogTail)
	hi := MinVersion(auth.info.LastUpdate, rep.info.LastUpdate)
	keys := sharedVersions(auth.byV, rep.byV, lo, hi)

	var dp *Version
	for i := len(keys) - 1; i >= 0; i-- {
		v := keys[i]
		ae, aok := auth.byV[v]
		re, rok := rep.byV[v]
		if aok && rok && ae.SameAs(re) {
			vv := v
			dp = &vv
			break
		}
	}
	p.DivergencePoint = dp

	for i := len(rep.log) - 1; i >= 0; i-- {
		e := rep.log[i]
		if !e.Version.After(auth.info.LogTail) {
			continue
		}
		ae, aok := auth.byV[e.Version]
		if aok && ae.SameAs(e) {
			continue
		}
		if dp != nil && !e.Version.After(*dp) {
			// Below the divergence point the logs agree, so this can only be
			// a hole in the authority's own log; surface it instead of
			// silently rewriting history.
			p.Warnings = append(p.Warnings, fmt.Sprintf(
				"authority is missing %s which %s still holds", e.Version, rep.osd))
			continue
		}
		d := DivergentEntry{Entry: e}
		if aok {
			copy := ae
			d.AuthEntry = &copy
		}
		p.Divergent = append(p.Divergent, d)
	}

	missingByObject := make(map[string]MissingObject)
	for _, e := range auth.log {
		if re, ok := rep.byV[e.Version]; ok {
			if re.SameAs(e) {
				continue
			}
		} else if rep.info.StableAt(e.Version) {
			// The replica has already folded this version into its fully
			// replicated prefix, so the object state is there even though
			// the log entry is gone.
			continue
		}
		cur, ok := missingByObject[e.Object]
		if !ok || e.Version.After(cur.Version) {
			missingByObject[e.Object] = MissingObject{Object: e.Object, Version: e.Version, Op: e.Op}
		}
	}
	for _, m := range missingByObject {
		p.Missing = append(p.Missing, m)
	}
	sort.Slice(p.Missing, func(i, j int) bool {
		if c := p.Missing[i].Version.Compare(p.Missing[j].Version); c != 0 {
			return c < 0
		}
		return p.Missing[i].Object < p.Missing[j].Object
	})

	repull := make(map[string]bool, len(p.Missing))
	for _, m := range p.Missing {
		repull[m.Object] = true
	}

	// A rollback has to undo the whole divergent suffix of an object, so it
	// restores the prior version of the *oldest* divergent entry.
	oldest := make(map[string]LogEntry)
	for _, d := range p.Divergent {
		cur, ok := oldest[d.Entry.Object]
		if !ok || d.Entry.Version.Before(cur.Version) {
			oldest[d.Entry.Object] = d.Entry
		}
	}
	for obj, e := range oldest {
		rb := ObjectRollback{Object: obj, FromVersion: e.Version, Repull: repull[obj]}
		if e.PriorVersion != nil {
			v := *e.PriorVersion
			rb.RestoreTo = &v
		}
		p.Rollbacks = append(p.Rollbacks, rb)
	}
	sort.Slice(p.Rollbacks, func(i, j int) bool {
		if c := p.Rollbacks[i].FromVersion.Compare(p.Rollbacks[j].FromVersion); c != 0 {
			return c > 0
		}
		return p.Rollbacks[i].Object < p.Rollbacks[j].Object
	})

	if !backfill {
		switch {
		case len(p.Divergent) == 0 && len(p.Missing) == 0:
			p.Mode = ModeUpToDate
			p.Reason = "log matches the authoritative log"
		default:
			p.Mode = ModeLogRecovery
			p.Reason = fmt.Sprintf(
				"roll back %d divergent %s, pull %d missing object %s",
				len(p.Divergent), plural(len(p.Divergent), "entry", "entries"),
				len(p.Missing), plural(len(p.Missing), "revision", "revisions"))
		}
	}
	return p
}

func plural(n int, one, many string) string {
	if n == 1 {
		return one
	}
	return many
}

func sharedVersions(a, b map[Version]LogEntry, lo, hi Version) []Version {
	out := make([]Version, 0, len(a)+len(b))
	for v := range a {
		if !v.Before(lo) && !v.After(hi) {
			out = append(out, v)
		}
	}
	for v := range b {
		if v.Before(lo) || v.After(hi) {
			continue
		}
		if _, ok := a[v]; ok {
			continue
		}
		out = append(out, v)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Before(out[j]) })
	return out
}
