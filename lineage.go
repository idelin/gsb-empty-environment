package mirror

import (
	"fmt"
	"time"
)

// ValidateLineage reconstructs a root-to-tip path from a set of tags. If tip
// is the zero key, the unique leaf is selected. It rejects duplicate
// identities, missing predecessors, cycles, and non-monotonic TIDs.
func ValidateLineage(tags []Tag, tip TagKey) ([]Tag, error) {
	byKey := make(map[TagKey]Tag, len(tags))
	byTID := make(map[uint64][]TagKey)
	for _, tag := range tags {
		key := tag.Key()
		if key.SiteID == "" || key.TID == 0 {
			return nil, fmt.Errorf("%w: tag has empty identity", ErrTagChain)
		}
		if _, exists := byKey[key]; exists {
			return nil, fmt.Errorf("%w: duplicate tag %s", ErrTagChain, key)
		}
		byKey[key] = tag
		byTID[tag.TID] = append(byTID[tag.TID], key)
	}
	if len(byKey) == 0 {
		return nil, nil
	}
	if tip.IsZero() {
		referenced := make(map[TagKey]struct{})
		for _, tag := range byKey {
			parent := predecessorKey(tag, byKey, byTID)
			if !parent.IsZero() {
				referenced[parent] = struct{}{}
			}
		}
		var leaves []TagKey
		for key := range byKey {
			if _, ok := referenced[key]; !ok {
				leaves = append(leaves, key)
			}
		}
		if len(leaves) != 1 {
			return nil, fmt.Errorf("%w: expected one lineage leaf, found %d", ErrTagChain, len(leaves))
		}
		tip = leaves[0]
	}
	if _, ok := byKey[tip]; !ok {
		return nil, fmt.Errorf("%w: unknown tip %s", ErrTagChain, tip)
	}
	seen := make(map[TagKey]struct{})
	var reversed []Tag
	cur := tip
	for {
		if _, exists := seen[cur]; exists {
			return nil, fmt.Errorf("%w: predecessor cycle at %s", ErrTagChain, cur)
		}
		seen[cur] = struct{}{}
		tag, ok := byKey[cur]
		if !ok {
			return nil, fmt.Errorf("%w: missing tag %s", ErrTagChain, cur)
		}
		reversed = append(reversed, tag)
		parent := predecessorKey(tag, byKey, byTID)
		if parent.IsZero() {
			break
		}
		if parent.TID >= cur.TID {
			return nil, fmt.Errorf("%w: predecessor TID %d is not smaller than child TID %d", ErrTagChain, parent.TID, cur.TID)
		}
		if _, ok := byKey[parent]; !ok {
			return nil, fmt.Errorf("%w: missing predecessor %s of %s", ErrTagChain, parent, cur)
		}
		cur = parent
	}
	out := make([]Tag, len(reversed))
	for i := range reversed {
		out[len(reversed)-1-i] = reversed[i]
	}
	return out, nil
}

// DetectFork compares two complete tag chains and returns the exact branch
// point when they diverge. A nil fork with nil error means the lineages are
// compatible (one may still be behind the other).
func DetectFork(local, remote []Tag) (*Fork, error) {
	return detectFork(local, remote, TagKey{}, TagKey{}, nil, nil, "", "")
}

// DetectForkAt is DetectFork with explicit tip identities.
func DetectForkAt(local, remote []Tag, localTip, remoteTip TagKey) (*Fork, error) {
	return detectFork(local, remote, localTip, remoteTip, nil, nil, "", "")
}

// DetectSplitBrain is an alias for DetectFork.
func DetectSplitBrain(local, remote []Tag) (*Fork, error) {
	return DetectFork(local, remote)
}

func detectFork(
	localTags, remoteTags []Tag,
	localTip, remoteTip TagKey,
	localEntries, remoteEntries []JournalEntry,
	localSite, remoteSite string,
) (*Fork, error) {
	// Assign a best-effort site name for the standalone comparison API.
	if localSite == "" && !localTip.IsZero() {
		localSite = localTip.SiteID
	}
	if remoteSite == "" && !remoteTip.IsZero() {
		remoteSite = remoteTip.SiteID
	}
	lpath, err := ValidateLineage(localTags, localTip)
	if err != nil {
		return nil, err
	}
	rpath, err := ValidateLineage(remoteTags, remoteTip)
	if err != nil {
		return nil, err
	}
	if len(lpath) == 0 || len(rpath) == 0 {
		return nil, nil
	}
	if localTip.IsZero() {
		localTip = lpath[len(lpath)-1].Key()
	}
	if remoteTip.IsZero() {
		remoteTip = rpath[len(rpath)-1].Key()
	}
	if localSite == "" {
		localSite = localTip.SiteID
	}
	if remoteSite == "" {
		remoteSite = remoteTip.SiteID
	}

	// Compare the common prefix and detect metadata contradictions on tags
	// that claim the same identity.
	commonLen := 0
	for commonLen < len(lpath) && commonLen < len(rpath) {
		lt, rt := lpath[commonLen], rpath[commonLen]
		if lt.Key() != rt.Key() {
			break
		}
		if lt.PredecessorTagKey() != rt.PredecessorTagKey() ||
			lt.PredecessorEntryKey() != rt.PredecessorEntryKey() {
			return makeFork(lpath, rpath, commonLen-1, localTip, remoteTip,
				localSite, remoteSite, "shared tag has contradictory predecessor links"), nil
		}
		if fork := boundaryConflict(lpath, rpath, commonLen, localTip, remoteTip,
			localSite, remoteSite); fork != nil {
			return fork, nil
		}
		commonLen++
	}

	commonIdx := commonLen - 1
	localHasBranch := commonLen < len(lpath)
	remoteHasBranch := commonLen < len(rpath)

	if localHasBranch && remoteHasBranch {
		lkey := lpath[commonLen].Key()
		rkey := rpath[commonLen].Key()
		if lkey != rkey {
			return makeFork(lpath, rpath, commonIdx, localTip, remoteTip,
				localSite, remoteSite, "both branches contain a child not present on the other side"), nil
		}
		// Same child identity but diverging later will be found by the next
		// loop iteration or by the branch/tip checks below.
	}

	if localHasBranch && !remoteHasBranch {
		remoteCommon := rpath[commonLen-1]
		if !remoteCommon.Closed {
			return makeFork(lpath, rpath, commonIdx, localTip, remoteTip,
				localSite, remoteSite, "local created a child while remote tag remains open"), nil
		}
	}
	if remoteHasBranch && !localHasBranch {
		localCommon := lpath[commonLen-1]
		if !localCommon.Closed {
			lend, _ := localCommon.EffectiveEnd()
			rend, _ := remoteCommonEnd(rpath[commonLen-1])
			if lend > rend {
				return makeFork(lpath, rpath, commonIdx, localTip, remoteTip,
					localSite, remoteSite, "remote created a child after local continued the common tag"), nil
			}
		}
	}

	// A source may legitimately extend a closed shared tag. A sink that is
	// ahead of its source is also safe. Contradictory closed boundaries were
	// handled above. The remaining case is an open common tag where both
	// sides independently appended writes and therefore must be compared by
	// journal entry identity and content.
	if !localHasBranch && !remoteHasBranch && commonLen > 0 {
		if fork := entryConflict(lpath, rpath, commonLen-1, localEntries, remoteEntries,
			localTip, remoteTip, localSite, remoteSite); fork != nil {
			return fork, nil
		}
	}

	// Even when only the remote has a child, entries already known to both
	// sides must agree byte-for-byte.
	if fork := entryConflict(lpath, rpath, commonIdx, localEntries, remoteEntries,
		localTip, remoteTip, localSite, remoteSite); fork != nil {
		return fork, nil
	}
	return nil, nil
}

// boundaryConflict checks a shared tag for incompatible close/open state.
func boundaryConflict(
	lpath, rpath []Tag, idx int,
	localTip, remoteTip TagKey,
	localSite, remoteSite string,
) *Fork {
	lt, rt := lpath[idx], rpath[idx]
	lend, lsite := lt.EffectiveEnd()
	rend, rsite := rt.EffectiveEnd()
	if lt.Closed && rt.Closed {
		if lend != rend || lsite != rsite {
			return makeForkAt(lpath, rpath, idx, localTip, remoteTip,
				localSite, remoteSite, lend, lsite, rend, rsite,
				"shared tag was closed at different predecessor boundaries")
		}
		return nil
	}
	if lt.Closed && !rt.Closed && rend > lend {
		return makeForkAt(lpath, rpath, idx, localTip, remoteTip,
			localSite, remoteSite, lend, lsite, rend, rsite,
			"local tag closed while remote continued writing beyond its boundary")
	}
	if rt.Closed && !lt.Closed && lend > rend {
		return makeForkAt(lpath, rpath, idx, localTip, remoteTip,
			localSite, remoteSite, lend, lsite, rend, rsite,
			"remote tag closed while local continued writing beyond its boundary")
	}
	return nil
}

func remoteCommonEnd(tag Tag) (uint64, string) { return tag.EffectiveEnd() }

func entryConflict(
	lpath, rpath []Tag, commonIdx int,
	localEntries, remoteEntries []JournalEntry,
	localTip, remoteTip TagKey,
	localSite, remoteSite string,
) *Fork {
	if len(localEntries) == 0 || len(remoteEntries) == 0 {
		return nil
	}
	localByKey := make(map[EntryKey]JournalEntry, len(localEntries))
	for _, e := range localEntries {
		localByKey[e.Key()] = e
	}
	var boundary EntryKey
	for _, re := range remoteEntries {
		le, ok := localByKey[re.Key()]
		if !ok {
			continue
		}
		if le.TagKey() != re.TagKey() || !sameWrites(le.Writes, re.Writes) {
			reason := "same journal entry identity has different tag or block payload"
			var tag Tag
			if commonIdx >= 0 && commonIdx < len(lpath) {
				tag = lpath[commonIdx]
			}
			fork := &Fork{
				DetectedAt:         time.Now().UTC(),
				LocalSite:          localSite,
				RemoteSite:         remoteSite,
				LocalTip:           localTip,
				RemoteTip:          remoteTip,
				CommonTagKey:       tag.Key(),
				ForkEntryTID:       boundary.TID,
				ForkEntrySiteID:    boundary.SiteID,
				LocalForkEntryTID:  boundary.TID,
				RemoteForkEntryTID: boundary.TID,
				Reason:             reason,
			}
			if !tag.Key().IsZero() {
				tcopy := tag
				fork.CommonTag = &tcopy
			}
			return fork
		}
		boundary = re.Key()
	}
	return nil
}

func makeFork(
	lpath, rpath []Tag, commonIdx int,
	localTip, remoteTip TagKey,
	localSite, remoteSite, reason string,
) *Fork {
	var lend uint64
	var lsite string
	rend, rsite := uint64(0), ""
	if commonIdx >= 0 {
		lend, lsite = lpath[commonIdx].EffectiveEnd()
		rend, rsite = rpath[commonIdx].EffectiveEnd()
	}
	return makeForkAt(lpath, rpath, commonIdx, localTip, remoteTip,
		localSite, remoteSite, lend, lsite, rend, rsite, reason)
}

func makeForkAt(
	lpath, rpath []Tag, commonIdx int,
	localTip, remoteTip TagKey,
	localSite, remoteSite string,
	lend uint64, lsite string,
	rend uint64, rsite string,
	reason string,
) *Fork {
	fork := &Fork{
		DetectedAt:         time.Now().UTC(),
		LocalSite:          localSite,
		RemoteSite:         remoteSite,
		LocalTip:           localTip,
		RemoteTip:          remoteTip,
		ForkEntryTID:       minEntry(lend, lsite, rend, rsite),
		ForkEntrySiteID:    boundarySite(lend, lsite, rend, rsite),
		LocalForkEntryTID:  lend,
		RemoteForkEntryTID: rend,
		Reason:             reason,
	}
	if commonIdx >= 0 {
		tag := lpath[commonIdx]
		fork.CommonTag = &tag
		fork.CommonTagKey = tag.Key()
	}
	if commonIdx+1 < len(lpath) {
		fork.LocalBranchTag = lpath[commonIdx+1].Key()
	}
	if commonIdx+1 < len(rpath) {
		fork.RemoteBranchTag = rpath[commonIdx+1].Key()
	}
	return fork
}

func minEntry(lend uint64, lsite string, rend uint64, rsite string) uint64 {
	if lsite != rsite {
		if lend == 0 {
			return rend
		}
		if rend == 0 {
			return lend
		}
		return minUint64(lend, rend)
	}
	return minUint64(lend, rend)
}

func boundarySite(lend uint64, lsite string, rend uint64, rsite string) string {
	if lend == 0 {
		return rsite
	}
	if rend == 0 || lend <= rend {
		return lsite
	}
	return rsite
}

func minUint64(a, b uint64) uint64 {
	if a < b {
		return a
	}
	return b
}

func predecessorKey(tag Tag, byKey map[TagKey]Tag, byTID map[uint64][]TagKey) TagKey {
	if tag.PredecessorTagTID == 0 {
		return TagKey{}
	}
	if tag.PredecessorTagSiteID != "" {
		return TagKey{SiteID: tag.PredecessorTagSiteID, TID: tag.PredecessorTagTID}
	}
	// For manually constructed tags, infer the predecessor from its numeric
	// TID when that identity is unique in the supplied chain.
	candidates := byTID[tag.PredecessorTagTID]
	if len(candidates) == 1 {
		return candidates[0]
	}
	guess := TagKey{SiteID: tag.OriginSite, TID: tag.PredecessorTagTID}
	if _, ok := byKey[guess]; ok {
		return guess
	}
	if len(candidates) > 0 {
		return candidates[0]
	}
	return guess
}
