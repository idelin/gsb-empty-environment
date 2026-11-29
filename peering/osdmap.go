package peering

import "sort"

// OSDMap describes the cluster view of one PG at a given epoch: which OSDs
// form the acting set and which of them are marked up.
type OSDMap struct {
	Epoch   uint32
	Acting  []int
	Up      map[int]bool
	Size    int
	MinSize int
}

// IsUp reports whether osd is marked up in this map.
func (m OSDMap) IsUp(osd int) bool { return m.Up[osd] }

// UpInActing returns the sorted subset of the acting set that is marked up.
func (m OSDMap) UpInActing() []int {
	var up []int
	for _, osd := range m.Acting {
		if m.Up[osd] {
			up = append(up, osd)
		}
	}
	sort.Ints(up)
	return up
}

// PastInterval is a maximal run of epochs during which the acting set and
// the set of up OSDs did not change.
type PastInterval struct {
	First       uint32
	Last        uint32
	Acting      []int
	Up          []int
	MaybeWentRW bool
}

// RequiredContacts is the minimum number of interval members the primary
// must hear from before the interval can be considered covered:
// len(acting) - min_size + 1. Any acknowledged write reached at least
// min_size members, so contacting this many guarantees an intersection
// with every possibly-acknowledged write of the interval.
func (pi PastInterval) RequiredContacts(minSize int) int {
	n := len(pi.Acting) - minSize + 1
	if n < 1 {
		n = 1
	}
	return n
}

func sameMembers(a, b []int) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func sortedCopy(in []int) []int {
	out := append([]int(nil), in...)
	sort.Ints(out)
	return out
}

// BuildPastIntervals folds the OSDMap history strictly newer than
// lastEpochClean into past intervals. An interval is marked maybe_went_rw
// when its acting set was large enough to acknowledge client writes
// (len(acting) >= minSize) and not all of its members were confirmed down
// (at least one member still up in the map).
func BuildPastIntervals(maps []OSDMap, lastEpochClean uint32, minSize int) []PastInterval {
	var intervals []PastInterval
	for _, m := range maps {
		if m.Epoch <= lastEpochClean {
			continue
		}
		acting := sortedCopy(m.Acting)
		up := m.UpInActing()
		maybeRW := len(acting) >= minSize && len(up) > 0
		if n := len(intervals); n > 0 &&
			sameMembers(intervals[n-1].Acting, acting) &&
			sameMembers(intervals[n-1].Up, up) &&
			intervals[n-1].MaybeWentRW == maybeRW {
			intervals[n-1].Last = m.Epoch
			continue
		}
		intervals = append(intervals, PastInterval{
			First:       m.Epoch,
			Last:        m.Epoch,
			Acting:      acting,
			Up:          up,
			MaybeWentRW: maybeRW,
		})
	}
	return intervals
}

// CheckPastIntervalsCovered returns the maybe_went_rw intervals that are
// not yet covered by the collected pg_info responses. An interval is
// covered when, after excluding confirmed-down members, the primary has
// contacted at least RequiredContacts of the remaining members (or all of
// the remaining members when fewer than RequiredContacts survive). If any
// maybe_went_rw interval is uncovered the PG must stay DOWN: acknowledged
// writes may live only on members that cannot be reached.
func CheckPastIntervalsCovered(intervals []PastInterval, minSize int, contacted, confirmedDown map[int]bool) []PastInterval {
	var blocked []PastInterval
	for _, iv := range intervals {
		if !iv.MaybeWentRW {
			continue
		}
		alive := 0
		contactedAlive := 0
		for _, osd := range iv.Acting {
			if confirmedDown[osd] {
				continue
			}
			alive++
			if contacted[osd] {
				contactedAlive++
			}
		}
		if alive == 0 {
			// Every member is confirmed down: the interval cannot hold
			// the only copy of an acknowledged write that is still
			// reachable nowhere else in the history.
			continue
		}
		need := iv.RequiredContacts(minSize)
		if need > alive {
			need = alive
		}
		if contactedAlive < need {
			blocked = append(blocked, iv)
		}
	}
	return blocked
}
