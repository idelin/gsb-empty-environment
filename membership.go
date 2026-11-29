package kraft

import "fmt"

// Observe records that an observer has fetched the log through match. The
// leader uses this evidence for the AddVoter catch-up gate. Calling Observe for
// a current voter updates that voter's replication position instead.
func (replica *Replica) Observe(id NodeID, match Offset) error {
	replica.mu.Lock()
	defer replica.mu.Unlock()
	if replica.role != RoleLeader {
		return newError(CodeNotLeader, "only a leader can record catch-up progress")
	}
	if id == replica.id {
		return newError(CodeInvalidArgument, "leader cannot observe itself as a follower")
	}
	if match < NoOffset {
		return newError(CodeInvalidArgument, "observer match offset must be >= -1")
	}
	if match > replica.log.end() {
		match = replica.log.end()
	}

	if replica.activeVotersLocked().Contains(id) {
		if current, exists := replica.match[id]; !exists || match > current {
			replica.match[id] = match
		}
		replica.next[id] = match + 1
		replica.advanceHighWatermarkLocked()
		return nil
	}

	current := replica.observations[id]
	if match > current.match {
		current.match = match
	}
	current.epoch = replica.epoch
	current.count++
	replica.observations[id] = current
	replica.next[id] = match + 1
	return nil
}

// ObserverOffset returns the last observed replication offset for a non-voter.
func (replica *Replica) ObserverOffset(id NodeID) (Offset, bool) {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	current, exists := replica.observations[id]
	if !exists || current.count == 0 {
		return NoOffset, false
	}
	return current.match, true
}

// AddVoter appends a VotersRecord adding id to the active voter set.
//
// The call is rejected with ErrUnstableVoterSet when any earlier VotersRecord
// is still uncommitted. The target must also have a recent Observer fetch
// inside the configured caught-up threshold.
func (replica *Replica) AddVoter(id NodeID) (Offset, error) {
	replica.mu.Lock()
	defer replica.mu.Unlock()

	if replica.role == RoleResigned {
		return NoOffset, newError(CodeResigned, "leader committed its own removal")
	}
	if replica.role != RoleLeader {
		return NoOffset, newError(CodeNotLeader, "replica is not the leader")
	}
	if replica.hasUnstableVoterRecordLocked() {
		return NoOffset, newError(
			CodeUnstableVoterSet,
			fmt.Sprintf("latest VotersRecord at %d is above high watermark %d", replica.latestVoterOffsetLocked(), replica.highWatermark),
		)
	}
	if replica.removingSelf {
		return NoOffset, newError(CodeResigning, "leader is waiting for its removal to commit")
	}

	voters := replica.activeVotersLocked()
	if voters.Contains(id) {
		return NoOffset, newError(CodeVoterAlreadyVoter, fmt.Sprintf("node %s is already a voter", id))
	}
	current, observed := replica.observations[id]
	if !observed || current.count == 0 || current.epoch != replica.epoch {
		return NoOffset, newError(
			CodeVoterNotCaughtUp,
			fmt.Sprintf("node %s has no current-epoch observer fetch", id),
		)
	}
	leaderEnd := replica.log.end()
	minimumMatch := leaderEnd - replica.caughtUpThreshold
	if current.match < minimumMatch {
		return NoOffset, newError(
			CodeVoterNotCaughtUp,
			fmt.Sprintf("node %s at offset %d is behind leader offset %d (threshold %d)", id, current.match, leaderEnd, replica.caughtUpThreshold),
		)
	}

	entry := LogEntry{
		Type:   EntryVotersRecord,
		Voters: voters.With(id),
	}
	offset := replica.appendEntryLocked(entry)
	replica.match[id] = current.match
	replica.next[id] = current.match + 1
	delete(replica.observations, id)
	return offset, nil
}

// RemoveVoter appends a VotersRecord removing id from the active voter set.
//
// Removing the current leader is allowed. The leader keeps acting until the
// removal record reaches the high watermark of the new voter set, then
// transitions to RoleResigned and requires a new election.
func (replica *Replica) RemoveVoter(id NodeID) (Offset, error) {
	replica.mu.Lock()
	defer replica.mu.Unlock()

	if replica.role == RoleResigned {
		return NoOffset, newError(CodeResigned, "leader committed its own removal")
	}
	if replica.role != RoleLeader {
		return NoOffset, newError(CodeNotLeader, "replica is not the leader")
	}
	if replica.hasUnstableVoterRecordLocked() {
		return NoOffset, newError(
			CodeUnstableVoterSet,
			fmt.Sprintf("latest VotersRecord at %d is above high watermark %d", replica.latestVoterOffsetLocked(), replica.highWatermark),
		)
	}
	if replica.removingSelf {
		return NoOffset, newError(CodeResigning, "leader is waiting for its removal to commit")
	}

	voters := replica.activeVotersLocked()
	if !voters.Contains(id) {
		return NoOffset, newError(CodeUnknownVoter, fmt.Sprintf("node %s is not a voter", id))
	}
	nextVoters := voters.Without(id)
	if err := validateVoterSet(nextVoters); err != nil {
		return NoOffset, err
	}

	entry := LogEntry{
		Type:   EntryVotersRecord,
		Voters: nextVoters,
	}
	offset := replica.appendEntryLocked(entry)
	if id == replica.id {
		replica.removingSelf = true
		replica.removeOffset = offset
		replica.advanceHighWatermarkLocked()
	}
	return offset, nil
}

// HasUnstableVoterSet reports whether the latest VotersRecord is not yet
// committed. This is the condition that blocks another membership change.
func (replica *Replica) HasUnstableVoterSet() bool {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.hasUnstableVoterRecordLocked()
}

// SelfRemovalOffset returns the offset of the leader's pending or committed
// self-removal record.
func (replica *Replica) SelfRemovalOffset() (Offset, bool) {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	if replica.removeOffset < 0 {
		return NoOffset, false
	}
	return replica.removeOffset, true
}

func (replica *Replica) hasUnstableVoterRecordLocked() bool {
	latest := replica.latestVoterOffsetLocked()
	return latest >= 0 && latest > replica.highWatermark
}
