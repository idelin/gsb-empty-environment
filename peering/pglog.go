package peering

// LogEntry is a single PG log record. Entries are uniquely identified by
// their (epoch, version); two entries with the same version but different
// epochs are different writes, and the older-epoch one is an uncommitted
// divergent write that must be rolled back.
type LogEntry struct {
	Version EVersion
	Object  string
	Op      string
}

// PGLog is an OSD's copy of the PG log. Log is sorted ascending by version.
type PGLog struct {
	Head EVersion
	Tail EVersion
	Log  []LogEntry
}

// Contains reports whether an entry with exactly version v is present.
func (l PGLog) Contains(v EVersion) bool {
	for _, e := range l.Log {
		if e.Version == v {
			return true
		}
	}
	return false
}

// Info mirrors ceph pg_info_t: the positions a replica claims to have.
type Info struct {
	LastUpdate       EVersion
	LastComplete     EVersion
	LogTail          EVersion
	LastEpochStarted uint32
	LastEpochClean   uint32
	Incomplete       bool
}

// MissingItem records that an object must be brought from Have to Need.
type MissingItem struct {
	Object string
	Need   EVersion
	Have   EVersion
}

// Missing is the set of objects a replica must recover, keyed by object.
type Missing struct {
	Items map[string]MissingItem
}

// Empty reports whether there is nothing to recover.
func (m Missing) Empty() bool { return len(m.Items) == 0 }

// FindBestInfo elects the authoritative log shard from the collected
// pg_info responses. Incomplete replicas are excluded first; among the
// rest the highest last_update wins, ties are broken by the longer log
// (smaller log_tail) and then by the lower OSD id for determinism.
// ok is false when every candidate is incomplete.
func FindBestInfo(infos map[int]Info) (auth int, best Info, ok bool) {
	auth = -1
	for osd, info := range infos {
		if info.Incomplete {
			continue
		}
		if !ok || betterInfo(info, best) || (info == best && osd < auth) {
			auth, best, ok = osd, info, true
		}
	}
	return auth, best, ok
}

func betterInfo(a, b Info) bool {
	if c := a.LastUpdate.Compare(b.LastUpdate); c != 0 {
		return c > 0
	}
	return a.LogTail.Less(b.LogTail)
}

// MergeLog compares a peer's log against the authoritative log and returns
// the exact divergent entries the peer must roll back and the authoritative
// entries the peer is missing and must replay.
//
// An entry on the peer is divergent when it sits above the authoritative
// log tail but is not present (by exact eversion) in the authoritative
// log: either it was never acknowledged, or it carries the same version
// with an older epoch than the committed entry. An authoritative entry is
// missing on the peer when it is newer than the peer's last_update.
func MergeLog(authInfo Info, authLog PGLog, peerInfo Info, peerLog PGLog) (divergent, missing []LogEntry) {
	for _, e := range peerLog.Log {
		if !authLog.Tail.Less(e.Version) && e.Version != authLog.Tail {
			continue
		}
		if !authLog.Contains(e.Version) {
			divergent = append(divergent, e)
		}
	}
	for _, e := range authLog.Log {
		if peerInfo.LastUpdate.Less(e.Version) {
			missing = append(missing, e)
		}
	}
	return divergent, missing
}

// BuildMissing turns missing authoritative entries into a Missing set,
// filling Have with the newest non-divergent version of the object the
// peer still holds (zero when the object is absent entirely).
func BuildMissing(missing []LogEntry, peerLog PGLog, authLog PGLog) Missing {
	m := Missing{Items: map[string]MissingItem{}}
	for _, e := range missing {
		item := MissingItem{Object: e.Object, Need: e.Version}
		for i := len(peerLog.Log) - 1; i >= 0; i-- {
			pe := peerLog.Log[i]
			if pe.Object == e.Object && authLog.Contains(pe.Version) {
				item.Have = pe.Version
				break
			}
		}
		m.Items[e.Object] = item
	}
	return m
}
