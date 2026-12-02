package mirror

import (
	"fmt"
	"time"
)

// ReplicateFrom pulls a complete snapshot from source and incrementally
// replays tags and entries. If the lineages forked, no local tag, entry,
// cursor, or block is modified. The destination enters StateSplitBrain and
// the returned error unwraps to ErrSplitBrain.
func (r *Replica) ReplicateFrom(source *Replica) (ReplicationResult, error) {
	return r.ReplicateFromLimit(source, 0)
}

// ReplicateFromLimit is ReplicateFrom with an optional cap on newly applied
// entries. A cap of zero means unlimited. Existing entries are not counted,
// so repeated calls resume an interrupted replay exactly where it stopped.
func (r *Replica) ReplicateFromLimit(source *Replica, maxEntries int) (ReplicationResult, error) {
	if source == nil {
		return ReplicationResult{}, fmt.Errorf("mirror: nil replication source")
	}
	if source == r {
		return ReplicationResult{}, ErrSameSite
	}
	snap := source.Snapshot()
	return r.ApplySnapshotLimit(snap, maxEntries)
}

// ReplicateN is a convenient form of ReplicateFromLimit.
func (r *Replica) ReplicateN(source *Replica, maxEntries int) (ReplicationResult, error) {
	return r.ReplicateFromLimit(source, maxEntries)
}

// SyncFrom is an alias for ReplicateFrom; the variadic limit is optional.
func (r *Replica) SyncFrom(source *Replica, maxEntries ...int) (ReplicationResult, error) {
	n := 0
	if len(maxEntries) > 0 {
		n = maxEntries[0]
	}
	return r.ReplicateFromLimit(source, n)
}

// ApplySnapshot replays a copy-safe snapshot.
func (r *Replica) ApplySnapshot(snap Snapshot) (ReplicationResult, error) {
	return r.ApplySnapshotLimit(snap, 0)
}

// ApplySnapshotLimit replays a snapshot with an optional new-entry limit.
func (r *Replica) ApplySnapshotLimit(snap Snapshot, maxEntries int) (ReplicationResult, error) {
	if snap.SiteID == "" {
		return ReplicationResult{}, fmt.Errorf("mirror: snapshot has empty site id")
	}
	r.mu.Lock()
	defer r.mu.Unlock()

	if r.siteID == snap.SiteID {
		return ReplicationResult{}, ErrSameSite
	}
	if r.state == StateSplitBrain {
		return ReplicationResult{SourceSite: snap.SiteID, EntriesKept: len(r.entries), SplitBrain: r.split}, splitOrBusyError(r)
	}
	if r.state == StateRollingBack || r.state == StateResyncing {
		return ReplicationResult{}, splitOrBusyError(r)
	}
	if snap.State == StateSplitBrain {
		if snap.SplitBrain != nil {
			return ReplicationResult{SourceSite: snap.SiteID, SplitBrain: snap.SplitBrain}, splitErr(snap.SplitBrain)
		}
		return ReplicationResult{SourceSite: snap.SiteID}, ErrSplitBrain
	}
	if len(snap.Tags) == 0 {
		return ReplicationResult{}, fmt.Errorf("%w: snapshot has no tags", ErrTagChain)
	}

	remotePath, err := ValidateLineage(snap.Tags, snap.Tip)
	if err != nil {
		return ReplicationResult{}, err
	}
	if len(remotePath) == 0 {
		return ReplicationResult{}, fmt.Errorf("%w: empty remote lineage", ErrTagChain)
	}
	localPath := r.tagsLocked()
	localTip, ok := r.tipLocked()
	if !ok {
		return ReplicationResult{}, ErrTagChain
	}
	if snap.Tip.IsZero() {
		snap.Tip = remotePath[len(remotePath)-1].Key()
	}

	fork, err := detectFork(localPath, remotePath, localTip.Key(), snap.Tip,
		r.entries, snap.Entries, r.siteID, snap.SiteID)
	if err != nil {
		return ReplicationResult{}, err
	}
	if fork != nil {
		r.markSplitLocked(fork)
		return ReplicationResult{
			SourceSite:  snap.SiteID,
			EntriesKept: len(r.entries),
			SplitBrain:  fork,
		}, splitErr(fork)
	}

	tagsApplied, err := r.mergeRemoteTagsLocked(localPath, remotePath)
	if err != nil {
		return ReplicationResult{}, err
	}

	result := ReplicationResult{
		SourceSite:  snap.SiteID,
		TagsApplied: tagsApplied,
	}
	for _, remoteEntry := range snap.Entries {
		entry := remoteEntry.Clone()
		key := entry.Key()
		if _, exists := r.entryIdx[key]; exists {
			result.EntriesKept++
			continue
		}
		// Entries must reference a tag that exists in the accepted chain.
		tagKey, ok := r.resolveEntryTagLocked(entry, remotePath)
		if !ok {
			return ReplicationResult{}, fmt.Errorf("%w: entry %s references unknown tag %s",
				ErrTagChain, key, entry.TagKey())
		}
		entry.TagSiteID = tagKey.SiteID
		if maxEntries > 0 && result.EntriesApplied >= maxEntries {
			break
		}
		r.appendEntryLocked(entry, true)
		r.updateTagFromEntryLocked(entry)
		result.EntriesApplied++
		result.LastEntryTID = entry.TID
	}

	r.mergeCommitsLocked(snap.Commits, remotePath)
	if len(r.entries) > 0 && result.LastEntryTID == 0 {
		for _, e := range r.entries {
			if e.TID > result.LastEntryTID {
				result.LastEntryTID = e.TID
			}
		}
	}
	return result, nil
}

// ResyncBlocks copies only differing extents from a selected winner. It is
// normally used by the split-brain resolver, but is also exposed for an
// operator-directed repair. The lineages must be compatible; this method
// never copies from a replica whose lineage has a fork that has not first
// been resolved.
func (r *Replica) ResyncBlocks(winner *Replica) ([]BlockDelta, error) {
	if winner == nil {
		return nil, fmt.Errorf("mirror: nil resync winner")
	}
	if winner == r {
		return nil, ErrSameSite
	}
	winner.mu.RLock()
	winnerTags := winner.tagsLocked()
	winnerTip, _ := winner.tipLocked()
	winnerStore := winner.objects.clone()
	winnerEntries := cloneEntries(winner.entries)
	winner.mu.RUnlock()

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.state == StateSplitBrain || r.state == StateRollingBack {
		return nil, splitOrBusyError(r)
	}
	if r.state == StateResyncing {
		return nil, splitOrBusyError(r)
	}
	fork, err := detectFork(r.tagsLocked(), winnerTags, r.tipKeyLocked(), winnerTip.Key(),
		r.entries, winnerEntries, r.siteID, winner.siteID)
	if err != nil {
		return nil, err
	}
	if fork != nil {
		return nil, splitErr(fork)
	}
	deltas := diffStores(winnerStore, r.objects)
	for _, d := range deltas {
		r.objects.applyDelta(d)
	}
	return cloneDeltas(deltas), nil
}

func (r *Replica) markSplitLocked(fork *Fork) {
	if fork == nil {
		return
	}
	f := *fork
	r.split = &f
	r.state = StateSplitBrain
	r.writeTag = TagKey{}
}

func (r *Replica) mergeRemoteTagsLocked(localPath, remotePath []Tag) (int, error) {
	common := 0
	for common < len(localPath) && common < len(remotePath) &&
		localPath[common].Key() == remotePath[common].Key() {
		common++
	}
	if common < len(localPath) && common < len(remotePath) {
		return 0, fmt.Errorf("%w: divergent tag suffix", ErrTagChain)
	}

	// A tag that is open locally may have been closed on the source. Copy the
	// close boundary only after the fork check has proved it is consistent.
	applied := 0
	for i := 0; i < common; i++ {
		lt, rt := localPath[i], remotePath[i]
		if !lt.Closed && rt.Closed {
			lt.Closed = true
			lt.ClosedAt = rt.ClosedAt
			lt.EndEntryTID = rt.EndEntryTID
			lt.EndEntrySiteID = rt.EndEntrySiteID
			r.tags[lt.Key()] = lt
			applied++
		}
		if lt.LastEntryTID < rt.LastEntryTID {
			lt.LastEntryTID = rt.LastEntryTID
			lt.LastEntrySiteID = rt.LastEntrySiteID
			r.tags[lt.Key()] = lt
		}
		if lt.FirstEntryTID == 0 && rt.FirstEntryTID != 0 {
			lt.FirstEntryTID = rt.FirstEntryTID
			lt.FirstEntrySiteID = rt.FirstEntrySiteID
			r.tags[lt.Key()] = lt
		}
	}

	if len(localPath) > common {
		// The local site has a branch not known by the source. No split was
		// detected, which means the source is merely behind (its tip was a
		// closed shared tag). Keep the local branch and apply no new tags.
		return applied, nil
	}

	for i := common; i < len(remotePath); i++ {
		tag := remotePath[i]
		if i > 0 {
			parent := remotePath[i-1]
			if parent.TID >= tag.TID {
				return 0, fmt.Errorf("%w: tag %s is not monotonic after %s", ErrTagChain, tag.Key(), parent.Key())
			}
			if !parent.Closed {
				return 0, fmt.Errorf("%w: tag %s has parent %s still open", ErrTagChain, tag.Key(), parent.Key())
			}
		}
		if _, exists := r.tags[tag.Key()]; exists {
			return 0, fmt.Errorf("%w: duplicate remote tag %s", ErrTagChain, tag.Key())
		}
		if tag.PredecessorTagTID == 0 {
			return 0, fmt.Errorf("%w: non-root tag %s has no predecessor", ErrTagChain, tag.Key())
		}
		r.tags[tag.Key()] = tag
		r.lineage = append(r.lineage, tag.Key())
		if tag.TID >= r.nextTagTID {
			r.nextTagTID = tag.TID + 1
		}
		applied++
	}
	return applied, nil
}

func (r *Replica) resolveEntryTagLocked(entry JournalEntry, remotePath []Tag) (TagKey, bool) {
	key := entry.TagKey()
	if _, ok := r.tags[key]; ok {
		return key, true
	}
	// For manually built snapshots where TagSiteID was omitted, accept a
	// unique numeric TID in the source lineage.
	var found TagKey
	n := 0
	for _, tag := range remotePath {
		if tag.TID == entry.TagTID {
			found = tag.Key()
			n++
		}
	}
	if n == 1 {
		return found, true
	}
	return TagKey{}, false
}

func (r *Replica) updateTagFromEntryLocked(entry JournalEntry) {
	key := entry.TagKey()
	tag, ok := r.tags[key]
	if !ok {
		return
	}
	if tag.FirstEntryTID == 0 || entry.TID < tag.FirstEntryTID {
		tag.FirstEntryTID = entry.TID
		tag.FirstEntrySiteID = entry.OriginSite
	}
	if entry.TID >= tag.LastEntryTID {
		tag.LastEntryTID = entry.TID
		tag.LastEntrySiteID = entry.OriginSite
	}
	r.tags[key] = tag
}

func (r *Replica) mergeCommitsLocked(remote []CommitPosition, remotePath []Tag) {
	for _, pos := range remote {
		if pos.ClientID == "" || pos.EntryTID == 0 {
			continue
		}
		var found *JournalEntry
		if pos.EntrySiteID != "" {
			if idx, ok := r.entryIdx[EntryKey{SiteID: pos.EntrySiteID, TID: pos.EntryTID}]; ok {
				found = &r.entries[idx]
			}
		}
		if found == nil {
			for i := range r.entries {
				if r.entries[i].TID == pos.EntryTID {
					found = &r.entries[i]
					break
				}
			}
		}
		if found == nil {
			continue
		}
		prev, ok := r.commits[pos.ClientID]
		if ok && prev.EntryTID > pos.EntryTID {
			continue
		}
		if pos.EntrySiteID == "" {
			pos.EntrySiteID = found.OriginSite
		}
		pos.TagTID = found.TagTID
		pos.TagSiteID = found.TagKey().SiteID
		pos.UpdatedAt = time.Now().UTC()
		r.commits[pos.ClientID] = pos
	}
}

func (r *Replica) tipKeyLocked() TagKey {
	if len(r.lineage) == 0 {
		return TagKey{}
	}
	return r.lineage[len(r.lineage)-1]
}
