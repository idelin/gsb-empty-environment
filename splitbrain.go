package mirror

import (
	"fmt"
	"sync"
)

var arbitrationMu sync.Mutex

// Arbitrate resolves a split by retaining winner and rolling loser back to
// the exact common ancestor boundary. The winner becomes the primary and the
// loser becomes an active secondary. No writes are accepted while this
// operation is in progress.
//
// The function is safe to call after either errors.Is(err, ErrSplitBrain)
// from a replay or after an operator has inspected the recorded fork.
func Arbitrate(winner, loser *Replica) (*ResolutionResult, error) {
	if winner == nil || loser == nil {
		return nil, fmt.Errorf("mirror: nil arbitration participant")
	}
	if winner == loser {
		return nil, ErrSameSite
	}
	if winner.siteID == loser.siteID {
		return nil, ErrSameSite
	}

	arbitrationMu.Lock()
	defer arbitrationMu.Unlock()

	// Lock in a stable order so two operators cannot deadlock by choosing
	// opposite winners at the same time.
	if winner.siteID < loser.siteID {
		winner.mu.Lock()
		loser.mu.Lock()
		defer loser.mu.Unlock()
		defer winner.mu.Unlock()
	} else {
		loser.mu.Lock()
		winner.mu.Lock()
		defer winner.mu.Unlock()
		defer loser.mu.Unlock()
	}
	return arbitrateLocked(winner, loser)
}

// ResolveSplitBrain selects a winner by site ID.
func ResolveSplitBrain(winnerSiteID string, first, second *Replica) (*ResolutionResult, error) {
	if first == nil || second == nil {
		return nil, fmt.Errorf("mirror: nil arbitration participant")
	}
	switch winnerSiteID {
	case first.siteID:
		return Arbitrate(first, second)
	case second.siteID:
		return Arbitrate(second, first)
	default:
		return nil, fmt.Errorf("mirror: site %q is not one of the split participants", winnerSiteID)
	}
}

// RecoverFrom selects winner as authoritative and heals r, the loser.
func (r *Replica) RecoverFrom(winner *Replica) (*ResolutionResult, error) {
	return Arbitrate(winner, r)
}

func arbitrateLocked(winner, loser *Replica) (*ResolutionResult, error) {
	if loser.state == StateRollingBack || loser.state == StateResyncing {
		return nil, fmt.Errorf("%w: loser is already healing", ErrInvalidState)
	}

	winnerPath := winner.tagsLocked()
	loserPath := loser.tagsLocked()
	winnerTip, ok := winner.tipLocked()
	if !ok {
		return nil, ErrTagChain
	}
	loserTip, ok := loser.tipLocked()
	if !ok {
		return nil, ErrTagChain
	}
	fork, err := detectFork(loserPath, winnerPath, loserTip.Key(), winnerTip.Key(),
		loser.entries, winner.entries, loser.siteID, winner.siteID)
	if err != nil {
		return nil, err
	}
	if fork == nil {
		return nil, ErrNoSplitBrain
	}

	// Determine the portion of the loser's tag chain that belongs to the
	// shared ancestor branch.
	commonKey := fork.CommonTagKey
	commonCount := 0
	if !commonKey.IsZero() {
		for i := range loserPath {
			if loserPath[i].Key() == commonKey {
				commonCount = i + 1
				break
			}
		}
	}
	commonTags := make(map[TagKey]struct{}, commonCount)
	for i := 0; i < commonCount; i++ {
		commonTags[loserPath[i].Key()] = struct{}{}
	}

	retain := retainedPrefixCount(loser, commonTags, fork.ForkEntryTID)
	oldLineageLen := len(loser.lineage)
	oldEntriesLen := len(loser.entries)
	loser.state = StateRollingBack

	// Rollback journal and tag ancestry to the shared prefix.
	keptEntries := cloneEntries(loser.entries[:retain])
	loser.entries = keptEntries
	loser.entryIdx = make(map[EntryKey]int, len(keptEntries))
	for i := range keptEntries {
		loser.entryIdx[keptEntries[i].Key()] = i
	}
	loser.lineage = append([]TagKey(nil), loser.lineage[:commonCount]...)
	loser.tags = make(map[TagKey]Tag, commonCount)
	for i := 0; i < commonCount; i++ {
		key := loserPath[i].Key()
		loser.tags[key] = loserPath[i]
	}
	loser.nextTagTID = 2
	for _, tag := range loser.tags {
		if tag.TID >= loser.nextTagTID {
			loser.nextTagTID = tag.TID + 1
		}
	}
	loser.rebuildBlocksLocked()
	rewindCommitsLocked(loser)

	// Compute only the extents that differ from the selected winner after
	// rollback. This is the differential block resync step.
	deltas := diffStores(winner.objects, loser.objects)
	loser.state = StateResyncing
	for _, delta := range deltas {
		loser.objects.applyDelta(delta)
	}

	// Adopt the winner's tag chain exactly. This moves tags after the fork
	// (if any) and refreshes close metadata on the shared prefix.
	winnerPath = winner.tagsLocked()
	loser.tags = make(map[TagKey]Tag, len(winnerPath))
	loser.lineage = make([]TagKey, 0, len(winnerPath))
	for _, tag := range winnerPath {
		loser.tags[tag.Key()] = tag
		loser.lineage = append(loser.lineage, tag.Key())
		if tag.TID >= loser.nextTagTID {
			loser.nextTagTID = tag.TID + 1
		}
	}
	if len(loser.lineage) == 0 {
		loser.nextTagTID = 2
	}

	// Install the winner's journal suffix. The local shared prefix was
	// already verified byte-for-byte by entryConflict during fork detection.
	replayed := 0
	for _, entry := range winner.entries {
		if _, exists := loser.entryIdx[entry.Key()]; exists {
			continue
		}
		loser.appendEntryLocked(entry, false)
		replayed++
	}
	loser.nextEntryTID = 1
	for _, entry := range loser.entries {
		if entry.TID >= loser.nextEntryTID {
			loser.nextEntryTID = entry.TID + 1
		}
	}
	mergeCommitPositionsLocked(loser, winner.commits)

	// The winner is authoritative immediately after arbitration.
	winner.role = RolePrimary
	winner.state = StateActive
	winner.split = nil
	winnerTip, _ = winner.tipLocked()
	if winnerTip.Closed {
		winner.writeTag = TagKey{}
	} else {
		winner.writeTag = winnerTip.Key()
	}

	loser.role = RoleSecondary
	loser.state = StateActive
	loser.writeTag = TagKey{}
	loser.split = nil

	rolledBackTags := oldLineageLen - commonCount
	if rolledBackTags < 0 {
		rolledBackTags = 0
	}
	rolledBackEntries := oldEntriesLen - retain
	if rolledBackEntries < 0 {
		rolledBackEntries = 0
	}
	return &ResolutionResult{
		WinnerSite:        winner.siteID,
		LoserSite:         loser.siteID,
		Fork:              fork,
		RolledBackEntries: rolledBackEntries,
		RolledBackTags:    rolledBackTags,
		ReplayedEntries:   replayed,
		ResyncedBlocks:    len(deltas),
		Deltas:            cloneDeltas(deltas),
	}, nil
}

func retainedPrefixCount(loser *Replica, commonTags map[TagKey]struct{}, boundary uint64) int {
	if len(commonTags) == 0 {
		return 0
	}
	for i, entry := range loser.entries {
		if _, ok := commonTags[entry.TagKey()]; !ok {
			return i
		}
		if entry.TID > boundary {
			return i
		}
	}
	return len(loser.entries)
}

func rewindCommitsLocked(r *Replica) {
	for client, pos := range r.commits {
		key := EntryKey{SiteID: pos.EntrySiteID, TID: pos.EntryTID}
		if pos.EntrySiteID == "" {
			key.SiteID = ""
		}
		found := false
		if key.SiteID != "" {
			_, found = r.entryIdx[key]
		} else {
			for _, e := range r.entries {
				if e.TID == pos.EntryTID {
					found = true
					break
				}
			}
		}
		if found {
			continue
		}
		if len(r.entries) == 0 {
			delete(r.commits, client)
			continue
		}
		last := r.entries[len(r.entries)-1]
		pos.EntryTID = last.TID
		pos.EntrySiteID = last.OriginSite
		pos.TagTID = last.TagTID
		pos.TagSiteID = last.TagKey().SiteID
		r.commits[client] = pos
	}
}

func mergeCommitPositionsLocked(dst *Replica, src map[string]CommitPosition) {
	for client, pos := range src {
		if pos.EntryTID == 0 {
			continue
		}
		found := false
		if pos.EntrySiteID != "" {
			_, found = dst.entryIdx[EntryKey{SiteID: pos.EntrySiteID, TID: pos.EntryTID}]
		}
		if !found {
			for _, e := range dst.entries {
				if e.TID == pos.EntryTID {
					found = true
					break
				}
			}
		}
		if !found {
			continue
		}
		prev, exists := dst.commits[client]
		if exists && prev.EntryTID > pos.EntryTID {
			continue
		}
		pos.UpdatedAt = prev.UpdatedAt
		dst.commits[client] = pos
	}
}
