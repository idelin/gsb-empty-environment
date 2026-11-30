package peering

import (
	"fmt"
)

// historyAnalysis is the outcome of reasoning about PastIntervals before any
// log is examined.
type historyAnalysis struct {
	// reasons explains why the PG must refuse to activate.
	reasons []string
	// floor is the oldest version an authoritative log must still retain so
	// that no possibly-acknowledged write can fall out of it. hasFloor is
	// false when the history cannot constrain the choice.
	floor    Version
	hasFloor bool
	// deadIntervals lists the maybe-went-rw intervals whose acting sets are
	// entirely unreachable; they are the direct cause of incompleteness.
	deadIntervals []Interval
}

// analyzeHistory applies the "did we lose the last commits?" rule.
//
// A write is acknowledged only after MinSize replicas of the then-current
// acting set applied it. If every member of some maybe-went-rw interval is now
// unreachable, then any write acknowledged in that interval could exist only
// on those lost OSDs. Peering cannot prove that nothing was lost, so it must
// refuse to activate, exactly like Ceph marks the PG down when the prior set
// of a went-rw interval is empty.
//
// The same reasoning yields the log floor: every reachable member of a
// maybe-went-rw interval might hold unique acknowledged data up to its
// last_update. The authority must retain that version. A member whose entire
// history is already superseded by another reachable OSD's stable prefix
// carries nothing unique and can be excluded, which keeps the requirement
// compatible with ordinary backfill of lagging replicas.
func analyzeHistory(in Input) historyAnalysis {
	var ha historyAnalysis

	liveHolders := make(map[OSDID]bool)
	var ordered []OSDID
	for _, iv := range in.PastIntervals {
		if !iv.MaybeWentRW {
			continue
		}
		var alive []OSDID
		for _, o := range iv.Acting {
			if _, ok := in.Infos[o]; ok {
				alive = append(alive, o)
				if !liveHolders[o] {
					liveHolders[o] = true
					ordered = append(ordered, o)
				}
			}
		}
		if len(alive) == 0 {
			ha.deadIntervals = append(ha.deadIntervals, iv)
			ha.reasons = append(ha.reasons, fmt.Sprintf(
				"past interval %s may have acknowledged writes but none of its acting osds are reachable; committed data may already be lost",
				iv))
		}
	}
	if len(ha.deadIntervals) > 0 {
		return ha
	}

	hasFloor := false
	for _, o := range ordered {
		info := in.Infos[o]
		if containedElsewhere(in, o) {
			continue
		}
		if !hasFloor || info.LastUpdate.Before(ha.floor) {
			ha.floor = info.LastUpdate
			hasFloor = true
		}
	}
	if !hasFloor {
		// Every reachable holder is superseded. Nothing unique is at stake,
		// so require only that the authority reach back to the oldest
		// surviving last_update; this keeps the rule total without
		// inventing a constraint.
		for _, o := range ordered {
			info := in.Infos[o]
			if !hasFloor || info.LastUpdate.Before(ha.floor) {
				ha.floor = info.LastUpdate
				hasFloor = true
			}
		}
	}
	ha.hasFloor = hasFloor
	return ha
}

// containedElsewhere reports whether some other reachable OSD has already
// replicated every effect o could hold into its stable prefix.
func containedElsewhere(in Input, o OSDID) bool {
	info := in.Infos[o]
	for _, p := range sortedOSDIDs(in.Infos) {
		if p == o {
			continue
		}
		if !in.Infos[p].LastComplete.Before(info.LastUpdate) {
			return true
		}
	}
	return false
}
