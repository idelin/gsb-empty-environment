package peering

import (
	"fmt"
	"sort"
)

// RejectedCandidate explains why a reachable OSD was not accepted as the
// authoritative log.
type RejectedCandidate struct {
	OSD    OSDID  `json:"osd"`
	Reason string `json:"reason"`
}

// Authority is the OSD whose log peering will treat as truth. Every other
// acting replica is repaired towards it.
type Authority struct {
	OSD           OSDID               `json:"osd"`
	Info          PgInfo              `json:"info"`
	LastCommitted Version             `json:"last_committed"`
	Rejected      []RejectedCandidate `json:"rejected,omitempty"`
	Reason        string              `json:"reason"`
}

type candidate struct {
	osd  OSDID
	info PgInfo
	log  []LogEntry
	byV  map[Version]LogEntry
}

func newCandidate(in Input, osd OSDID, info PgInfo) *candidate {
	entries := in.Logs[osd]
	return &candidate{
		osd:  osd,
		info: info,
		log:  entries,
		byV:  indexLog(entries),
	}
}

type run struct {
	in  Input
	ci  commitIndex
	ha  historyAnalysis
	byO map[OSDID]*candidate
}

func newRun(in Input, ci commitIndex, ha historyAnalysis) *run {
	r := &run{in: in, ci: ci, ha: ha, byO: make(map[OSDID]*candidate, len(in.Infos))}
	for _, osd := range sortedOSDIDs(in.Infos) {
		r.byO[osd] = newCandidate(in, osd, in.Infos[osd])
	}
	return r
}

// orderCandidates sorts the valid candidates: newest log first, then the one
// that has been active longest, then the one retaining the most history, and
// finally by OSD id so the result is deterministic.
func orderCandidates(cands []*candidate) {
	sort.Slice(cands, func(i, j int) bool {
		a, b := cands[i], cands[j]
		if c := a.info.LastUpdate.Compare(b.info.LastUpdate); c != 0 {
			return c > 0
		}
		if a.info.LastEpochStarted != b.info.LastEpochStarted {
			return a.info.LastEpochStarted > b.info.LastEpochStarted
		}
		if c := a.info.LogTail.Compare(b.info.LogTail); c != 0 {
			return c < 0
		}
		return a.osd < b.osd
	})
}

// selectAuthority picks the authoritative log shard.
//
// A candidate is usable only if all of the following hold:
//
//  1. it is a reachable member of the acting set;
//  2. its log still reaches back to the oldest version that any reachable
//     member of a maybe-went-rw interval might hold, so no possibly
//     acknowledged write has already fallen out of the log;
//  3. it carries every version that is provably committed, and carries those
//     versions identically, so replaying towards it cannot drop or contradict
//     an acknowledged write.
//
// Among the usable candidates the newest last_update wins, which is the Ceph
// rule: the authority is the log that has seen the most, subject to being able
// to cover everything the older ones might still need.
func (r *run) selectAuthority() (*candidate, []RejectedCandidate) {
	var usable []*candidate
	var rejected []RejectedCandidate

	for _, osd := range r.in.Acting {
		_, ok := r.in.Infos[osd]
		if !ok {
			continue
		}
		c := r.byO[osd]
		if reason, ok := r.rejectReason(c); !ok {
			rejected = append(rejected, RejectedCandidate{OSD: osd, Reason: reason})
			continue
		}
		usable = append(usable, c)
	}
	orderCandidates(usable)
	if len(usable) == 0 {
		return nil, rejected
	}
	return usable[0], rejected
}

func (r *run) rejectReason(c *candidate) (string, bool) {
	if c.info.LogTail.After(c.info.LastUpdate) {
		return fmt.Sprintf("log_tail %s is after last_update %s", c.info.LogTail, c.info.LastUpdate), false
	}
	if r.ha.hasFloor && !r.ha.floor.IsZero() && c.info.LogTail.After(r.ha.floor) {
		return fmt.Sprintf(
			"log_tail %s is newer than %s, the oldest version a reachable member of a maybe-went-rw interval may still hold",
			c.info.LogTail, r.ha.floor), false
	}
	if r.ha.hasFloor && !r.ha.floor.IsZero() &&
		c.info.LastUpdate.Before(r.ha.floor) && c.info.LastComplete.Before(r.ha.floor) {
		return fmt.Sprintf(
			"last_update %s and last_complete %s are both older than %s, the oldest version a reachable member of a maybe-went-rw interval may still hold",
			c.info.LastUpdate, c.info.LastComplete, r.ha.floor), false
	}
	for _, v := range r.ci.versions {
		want := r.ci.canonical[v]
		if Covers(c.info, c.byV, v, want) {
			continue
		}
		if v.After(c.info.LastUpdate) {
			return fmt.Sprintf(
				"last_update %s does not include committed version %s, so it cannot cover every commit made since last_epoch_started %d",
				c.info.LastUpdate, v, c.info.LastEpochStarted), false
		}
		if v.After(c.info.LastComplete) && v.Before(c.info.LogTail) {
			return fmt.Sprintf("committed version %s has already been trimmed (log_tail %s, last_complete %s)",
				v, c.info.LogTail, c.info.LastComplete), false
		}
		return fmt.Sprintf("log carries a conflicting effect at committed version %s", v), false
	}
	return "", true
}
