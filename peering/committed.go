package peering

import (
	"fmt"
)

// CommittedVersion is a version that peering considers durable: at least
// MinSize reachable OSDs reported the very same effect at that version.
type CommittedVersion struct {
	Version Version  `json:"version"`
	Entry   LogEntry `json:"entry"`
	Holders []OSDID  `json:"holders"`
}

// commitIndex answers "which versions are known to be committed?" using only
// what reachable OSDs reported. A version observed identically on fewer than
// MinSize reachable OSDs is *possibly* committed but unproven: it may live on
// a peer that is currently unreachable.
type commitIndex struct {
	canonical map[Version]LogEntry
	holders   map[Version][]OSDID
	versions  []Version
	max       Version
}

func variantKey(e LogEntry) string {
	prior := "-"
	if e.PriorVersion != nil {
		prior = e.PriorVersion.String()
	}
	return fmt.Sprintf("%s\x00%d\x00%s", e.Object, e.Op, prior)
}

func buildCommitIndex(in Input) commitIndex {
	type variant struct {
		entry   LogEntry
		holders []OSDID
	}
	seen := make(map[Version]map[string]*variant)
	for _, osd := range sortedOSDIDs(in.Logs) {
		if _, ok := in.Infos[osd]; !ok {
			continue
		}
		for _, e := range in.Logs[osd] {
			byKey := seen[e.Version]
			if byKey == nil {
				byKey = make(map[string]*variant)
				seen[e.Version] = byKey
			}
			key := variantKey(e)
			v := byKey[key]
			if v == nil {
				v = &variant{entry: e}
				byKey[key] = v
			}
			v.holders = append(v.holders, osd)
		}
	}

	idx := commitIndex{
		canonical: make(map[Version]LogEntry),
		holders:   make(map[Version][]OSDID),
	}
	for _, ver := range sortedVersions(seen) {
		var best *variant
		var bestKey string
		for key, v := range seen[ver] {
			if best == nil ||
				len(v.holders) > len(best.holders) ||
				(len(v.holders) == len(best.holders) && key < bestKey) {
				best, bestKey = v, key
			}
		}
		if best == nil || len(best.holders) < in.MinSize {
			continue
		}
		idx.canonical[ver] = best.entry
		idx.holders[ver] = append([]OSDID(nil), best.holders...)
		idx.versions = append(idx.versions, ver)
		if ver.After(idx.max) {
			idx.max = ver
		}
	}
	return idx
}

// Covers reports whether an OSD holding info and log carries the effect want
// at version v, either inside its retained log or inside its fully replicated
// stable prefix.
func Covers(info PgInfo, log map[Version]LogEntry, v Version, want LogEntry) bool {
	if e, ok := log[v]; ok {
		return e.SameAs(want)
	}
	return !v.After(info.LastComplete)
}

// Committed returns the committed versions in ascending order, for auditing.
func (ci commitIndex) Committed() []CommittedVersion {
	out := make([]CommittedVersion, 0, len(ci.versions))
	for _, v := range ci.versions {
		out = append(out, CommittedVersion{
			Version: v,
			Entry:   ci.canonical[v],
			Holders: append([]OSDID(nil), ci.holders[v]...),
		})
	}
	return out
}
