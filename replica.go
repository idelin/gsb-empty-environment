package kraft

import (
	"fmt"
	"sync"
)

type observation struct {
	match Offset
	epoch Epoch
	count uint64
}

// Replica is the in-memory KRaft quorum state machine for one controller.
//
// A Replica is safe for concurrent method calls. Every public method takes the
// replica's state lock; a VotersRecord becomes part of ActiveVoters as soon as
// it is appended, regardless of the high watermark.
type Replica struct {
	mu sync.RWMutex

	id NodeID

	role         Role
	epoch        Epoch
	votedFor     NodeID
	hasVoted     bool
	leader       NodeID
	hasLeader    bool
	electionNext bool

	baseVoters VoterSet
	snapshot   *Snapshot
	log        writeAheadLog

	highWatermark Offset

	match        map[NodeID]Offset
	next         map[NodeID]Offset
	observations map[NodeID]observation
	votes        map[NodeID]bool

	caughtUpThreshold Offset
	removingSelf      bool
	removeOffset      Offset
}

// Option customizes a Replica at construction time.
type Option func(*Replica)

// WithCaughtUpThreshold sets the maximum allowed lag between the leader's log
// end and an observer's replicated offset when promoting that observer.
func WithCaughtUpThreshold(threshold Offset) Option {
	return func(replica *Replica) {
		if threshold < 0 {
			threshold = 0
		}
		replica.caughtUpThreshold = threshold
	}
}

// WithInitialEpoch sets the starting epoch. It is primarily useful when
// reconstructing a restarted controller.
func WithInitialEpoch(epoch Epoch) Option {
	return func(replica *Replica) {
		replica.epoch = epoch
	}
}

// NewReplica creates a controller replica. If id is in voters, the replica
// starts as a follower; otherwise it starts as an observer.
func NewReplica(id NodeID, voters VoterSet, options ...Option) *Replica {
	replica := &Replica{
		id:                id,
		baseVoters:        voters.Clone(),
		log:               newWriteAheadLog(0),
		highWatermark:     NoOffset,
		match:             make(map[NodeID]Offset),
		next:              make(map[NodeID]Offset),
		observations:      make(map[NodeID]observation),
		votes:             make(map[NodeID]bool),
		caughtUpThreshold: DefaultCaughtUpThreshold,
		removeOffset:      NoOffset,
	}
	if voters.Contains(id) {
		replica.role = RoleFollower
	} else {
		replica.role = RoleObserver
	}
	for _, option := range options {
		if option != nil {
			option(replica)
		}
	}
	return replica
}

// ID returns the replica's node id.
func (replica *Replica) ID() NodeID {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.id
}

// Role returns the current quorum role.
func (replica *Replica) Role() Role {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.role
}

// Epoch returns the current KRaft epoch.
func (replica *Replica) Epoch() Epoch {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.epoch
}

// Leader returns the currently known leader and whether one is known.
func (replica *Replica) Leader() (NodeID, bool) {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.leader, replica.hasLeader
}

// HighWatermark returns the highest committed log offset, or -1 when nothing
// has been committed.
func (replica *Replica) HighWatermark() Offset {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.highWatermark
}

// LogEnd returns the last retained log offset, or -1 for an empty log.
func (replica *Replica) LogEnd() Offset {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.log.end()
}

// LogStart returns the first retained log offset.
func (replica *Replica) LogStart() Offset {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.log.base
}

// ActiveVoters returns the voter set currently used for quorum decisions. It
// includes the latest appended VotersRecord even when that record is not yet
// committed.
func (replica *Replica) ActiveVoters() VoterSet {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.activeVotersLocked().Clone()
}

// CommittedVoters returns the voter set effective at the high watermark.
func (replica *Replica) CommittedVoters() VoterSet {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.configAtLocked(replica.highWatermark).Clone()
}

// LatestVoterOffset returns the offset of the latest VotersRecord in the log,
// or -1 when the voter set comes only from the initial or snapshot state.
func (replica *Replica) LatestVoterOffset() Offset {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.latestVoterOffsetLocked()
}

// ElectionPending reports whether a resigned leader has requested a new
// election.
func (replica *Replica) ElectionPending() bool {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.electionNext
}

// CaughtUpThreshold returns the configured AddVoter catch-up allowance.
func (replica *Replica) CaughtUpThreshold() Offset {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.caughtUpThreshold
}

// MatchOffset returns the latest replicated offset known for id.
func (replica *Replica) MatchOffset(id NodeID) Offset {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.match[id]
}

// NextOffsetFor returns the next log offset the leader will send to id.
func (replica *Replica) NextOffsetFor(id NodeID) Offset {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	if !replica.hasLeader || replica.role != RoleLeader {
		return replica.log.end() + 1
	}
	if next, exists := replica.next[id]; exists {
		return next
	}
	return replica.log.end() + 1
}

// SetNextOffsetFor overrides the next log offset for a follower or observer.
// The simulator uses this to begin replication from a peer's current log end.
func (replica *Replica) SetNextOffsetFor(id NodeID, next Offset) error {
	replica.mu.Lock()
	defer replica.mu.Unlock()
	if replica.role != RoleLeader {
		return newError(CodeNotLeader, "only a leader can set replication offsets")
	}
	if next < NoOffset {
		return newError(CodeInvalidArgument, "next offset must be >= -1")
	}
	replica.next[id] = next
	return nil
}

// EntryAt returns a copy of the entry at offset. The second result is false if
// the entry has been compacted or does not exist.
func (replica *Replica) EntryAt(offset Offset) (LogEntry, bool) {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	entry, exists := replica.log.entryAt(offset)
	if !exists {
		return LogEntry{}, false
	}
	return entry.Clone(), true
}

// Entries returns copies of all currently retained log entries.
func (replica *Replica) Entries() []LogEntry {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	return replica.log.cloneEntries()
}

// Append appends a command entry while this replica is leader.
func (replica *Replica) Append(data []byte) (Offset, error) {
	replica.mu.Lock()
	defer replica.mu.Unlock()
	if replica.role == RoleResigned {
		return NoOffset, newError(CodeResigned, "leader committed its own removal")
	}
	if replica.role != RoleLeader {
		return NoOffset, newError(CodeNotLeader, "replica is not the leader")
	}
	if replica.removingSelf {
		return NoOffset, newError(CodeResigning, "leader is waiting for its removal to commit")
	}
	entry := LogEntry{
		Type: EntryCommand,
		Data: append([]byte(nil), data...),
	}
	offset := replica.appendEntryLocked(entry)
	replica.advanceHighWatermarkLocked()
	return offset, nil
}

// StartElection begins a campaign in the supplied epoch. The candidate must be
// in its own active voter set and the epoch must be newer than the current one.
func (replica *Replica) StartElection(epoch Epoch) error {
	replica.mu.Lock()
	defer replica.mu.Unlock()
	if replica.role == RoleLeader {
		return newError(CodeInvalidArgument, "leader is already active")
	}
	if epoch <= replica.epoch {
		return newError(CodeStaleEpoch, fmt.Sprintf("candidate epoch %d is not newer than %d", epoch, replica.epoch))
	}
	voters := replica.activeVotersLocked()
	if !voters.Contains(replica.id) {
		return newError(CodeVoterNotEligible, fmt.Sprintf("node %s is not an active voter", replica.id))
	}
	replica.epoch = epoch
	replica.role = RoleCandidate
	replica.hasVoted = true
	replica.votedFor = replica.id
	replica.hasLeader = false
	replica.electionNext = false
	replica.votes = map[NodeID]bool{replica.id: true}
	replica.observations = make(map[NodeID]observation)
	replica.maybeBecomeLeaderLocked(voters)
	return nil
}

// Campaign starts an election in the next epoch and returns that epoch.
func (replica *Replica) Campaign() (Epoch, error) {
	replica.mu.RLock()
	nextEpoch := replica.epoch + 1
	replica.mu.RUnlock()
	if err := replica.StartElection(nextEpoch); err != nil {
		return 0, err
	}
	return nextEpoch, nil
}

// ElectionRequest returns the vote request for the current candidacy.
func (replica *Replica) ElectionRequest() (VoteRequest, error) {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	if replica.role != RoleCandidate {
		return VoteRequest{}, newError(CodeInvalidArgument, "replica is not a candidate")
	}
	return VoteRequest{
		Epoch:         replica.epoch,
		Candidate:     replica.id,
		LastLogOffset: replica.log.end(),
		LastLogEpoch:  replica.lastLogEpochLocked(),
	}, nil
}

// HandleVote processes a KRaft epoch vote request.
func (replica *Replica) HandleVote(request VoteRequest) VoteResponse {
	replica.mu.Lock()
	defer replica.mu.Unlock()

	response := VoteResponse{
		Epoch: replica.epoch,
		Voter: replica.id,
	}
	if request.Epoch < replica.epoch {
		response.Code = CodeStaleEpoch
		return response
	}
	if request.Epoch > replica.epoch {
		replica.becomeFollowerLocked(request.Epoch)
		response.Epoch = replica.epoch
	}

	voters := replica.activeVotersLocked()
	if !voters.Contains(request.Candidate) {
		response.Code = CodeVoterNotEligible
		return response
	}
	if !voters.Contains(replica.id) {
		response.Code = CodeVoterNotEligible
		return response
	}
	if replica.hasVoted && replica.votedFor != request.Candidate {
		response.Code = CodeAlreadyVoted
		return response
	}
	if replica.role == RoleLeader {
		response.Code = CodeAlreadyVoted
		return response
	}
	if !candidateLogIsCurrent(
		request.LastLogOffset,
		request.LastLogEpoch,
		replica.log.end(),
		replica.lastLogEpochLocked(),
	) {
		response.Code = CodeLogOutOfDate
		return response
	}

	replica.epoch = request.Epoch
	replica.hasVoted = true
	replica.votedFor = request.Candidate
	replica.hasLeader = false
	replica.role = replica.roleForConfigLocked()
	response.Epoch = replica.epoch
	response.Granted = true
	return response
}

// RecordVote applies a vote response to the current candidacy. It returns true
// when this response causes the candidate to win.
func (replica *Replica) RecordVote(response VoteResponse) (bool, error) {
	replica.mu.Lock()
	defer replica.mu.Unlock()

	if response.Epoch < replica.epoch {
		return false, nil
	}
	if response.Epoch > replica.epoch {
		replica.becomeFollowerLocked(response.Epoch)
		return false, nil
	}
	if replica.role != RoleCandidate {
		return replica.role == RoleLeader, nil
	}
	if response.Granted && replica.activeVotersLocked().Contains(response.Voter) {
		replica.votes[response.Voter] = true
	}
	voters := replica.activeVotersLocked()
	replica.maybeBecomeLeaderLocked(voters)
	return replica.role == RoleLeader, nil
}

// BuildAppendEntries creates the next replication request for a peer whose
// next desired offset is supplied. If the peer needs an already-compacted
// prefix, ErrNeedSnapshot is returned.
func (replica *Replica) BuildAppendEntries(next Offset, maxEntries int) (AppendEntriesRequest, error) {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	if replica.role != RoleLeader {
		return AppendEntriesRequest{}, newError(CodeNotLeader, "replica is not the leader")
	}
	if next < replica.log.base {
		return AppendEntriesRequest{}, newError(CodeNeedSnapshot, "requested offset has been compacted")
	}
	if next < NoOffset {
		return AppendEntriesRequest{}, newError(CodeInvalidArgument, "next offset must be >= -1")
	}
	end := replica.log.end()
	if next > end+1 {
		next = end + 1
	}

	previousOffset := next - 1
	previousEpoch := Epoch(0)
	if previousOffset >= 0 {
		if previousOffset < replica.log.base {
			if replica.snapshot == nil || previousOffset != replica.snapshot.Offset {
				return AppendEntriesRequest{}, newError(CodeNeedSnapshot, "previous entry is not available")
			}
			previousEpoch = replica.snapshot.Epoch
		} else {
			entry, exists := replica.log.entryAt(previousOffset)
			if !exists {
				return AppendEntriesRequest{}, newError(CodeNeedSnapshot, "previous entry is not available")
			}
			previousEpoch = entry.Epoch
		}
	}

	entries := make([]LogEntry, 0)
	if next <= end {
		start := int(next - replica.log.base)
		stop := len(replica.log.entries)
		if maxEntries > 0 && start+maxEntries < stop {
			stop = start + maxEntries
		}
		for _, entry := range replica.log.entries[start:stop] {
			entries = append(entries, entry.Clone())
		}
	}

	return AppendEntriesRequest{
		Epoch:         replica.epoch,
		Leader:        replica.id,
		PrevLogOffset: previousOffset,
		PrevLogEpoch:  previousEpoch,
		Entries:       entries,
		LeaderCommit:  replica.highWatermark,
	}, nil
}

// HandleAppend processes a leader's replication request.
func (replica *Replica) HandleAppend(request AppendEntriesRequest) AppendEntriesResponse {
	replica.mu.Lock()
	defer replica.mu.Unlock()

	response := AppendEntriesResponse{
		Epoch:          replica.epoch,
		Follower:       replica.id,
		ConflictOffset: replica.log.end() + 1,
	}
	if request.Epoch < replica.epoch {
		response.Code = CodeStaleEpoch
		return response
	}
	if request.Epoch > replica.epoch {
		replica.becomeFollowerLocked(request.Epoch)
		response.Epoch = replica.epoch
	}
	if replica.role == RoleLeader {
		response.Code = CodeConflictingLeader
		return response
	}

	voters := replica.activeVotersLocked()
	continuingLeader := replica.hasLeader &&
		replica.leader == request.Leader &&
		request.Epoch == replica.epoch
	if !voters.Contains(request.Leader) && !continuingLeader {
		response.Code = CodeLeaderNotEligible
		return response
	}
	if replica.hasLeader && replica.leader != request.Leader {
		response.Code = CodeConflictingLeader
		return response
	}
	if replica.hasVoted && replica.votedFor != request.Leader && replica.role != RoleCandidate {
		response.Code = CodeConflictingLeader
		return response
	}

	if request.PrevLogOffset >= 0 {
		previousEpoch, exists := replica.epochAtLocked(request.PrevLogOffset)
		if !exists {
			response.Code = CodeMissingPrev
			if response.ConflictOffset < replica.log.base {
				response.ConflictOffset = replica.log.base
			}
			return response
		}
		if previousEpoch != request.PrevLogEpoch {
			response.Code = CodeLogMismatch
			response.ConflictOffset = request.PrevLogOffset
			return response
		}
	}

	expectedOffset := request.PrevLogOffset + 1
	for _, incoming := range request.Entries {
		if incoming.Offset != expectedOffset {
			response.Code = CodeInvalidAppend
			response.ConflictOffset = expectedOffset
			return response
		}
		if incoming.Offset < replica.log.base {
			if replica.snapshot == nil || incoming.Offset > replica.snapshot.Offset {
				response.Code = CodeInvalidAppend
				return response
			}
			expectedOffset++
			continue
		}
		if incoming.Offset > replica.log.end()+1 {
			response.Code = CodeInvalidAppend
			response.ConflictOffset = replica.log.end() + 1
			return response
		}

		existing, exists := replica.log.entryAt(incoming.Offset)
		if exists && existing.Epoch == incoming.Epoch {
			expectedOffset++
			continue
		}
		if incoming.Type == EntryVotersRecord {
			if err := validateVoterSet(incoming.Voters); err != nil {
				response.Code = CodeInvalidVoterSet
				response.ConflictOffset = incoming.Offset
				return response
			}
			previousVoters := replica.configAtLocked(incoming.Offset - 1)
			if !isSingleVoterChange(previousVoters, incoming.Voters) {
				response.Code = CodeInvalidVoterSet
				response.ConflictOffset = incoming.Offset
				return response
			}
		}
		if exists {
			if incoming.Offset <= replica.highWatermark {
				response.Code = CodeLogMismatch
				response.ConflictOffset = incoming.Offset
				return response
			}
			replica.log.truncateFrom(incoming.Offset)
		}
		replica.log.append(incoming.Clone())
		expectedOffset++
	}

	wasCandidate := replica.role == RoleCandidate
	replica.leader = request.Leader
	replica.hasLeader = true
	replica.role = replica.roleForConfigLocked()
	replica.electionNext = false
	if !replica.hasVoted || (wasCandidate && replica.votedFor != request.Leader) {
		replica.hasVoted = true
		replica.votedFor = request.Leader
	}
	replica.votes = make(map[NodeID]bool)

	if request.LeaderCommit > replica.highWatermark {
		commit := request.LeaderCommit
		if commit > replica.log.end() {
			commit = replica.log.end()
		}
		if commit > replica.highWatermark {
			replica.highWatermark = commit
		}
	}

	response.Epoch = replica.epoch
	response.Success = true
	response.Code = ""
	response.MatchOffset = replica.log.end()
	response.ConflictOffset = NoOffset
	return response
}

// HandleAppendResponse applies a follower or observer response while this
// replica is leader.
func (replica *Replica) HandleAppendResponse(response AppendEntriesResponse) error {
	replica.mu.Lock()
	defer replica.mu.Unlock()

	if response.Epoch < replica.epoch {
		return nil
	}
	if response.Epoch > replica.epoch {
		replica.becomeFollowerLocked(response.Epoch)
		return nil
	}
	if replica.role != RoleLeader {
		return newError(CodeNotLeader, "replica is not the leader")
	}

	voters := replica.activeVotersLocked()
	if response.Success {
		match := response.MatchOffset
		if match > replica.log.end() {
			match = replica.log.end()
		}
		if match < NoOffset {
			match = NoOffset
		}
		if voters.Contains(response.Follower) {
			if current, exists := replica.match[response.Follower]; !exists || match > current {
				replica.match[response.Follower] = match
			}
		} else {
			current := replica.observations[response.Follower]
			if match > current.match {
				current.match = match
			}
			current.epoch = replica.epoch
			current.count++
			replica.observations[response.Follower] = current
		}
		replica.next[response.Follower] = match + 1
		replica.advanceHighWatermarkLocked()
		return nil
	}

	next := response.ConflictOffset
	if next < replica.log.base {
		replica.next[response.Follower] = next
		return nil
	}
	currentNext, exists := replica.next[response.Follower]
	if !exists {
		currentNext = replica.log.end() + 1
	}
	if next >= currentNext && currentNext > replica.log.base {
		next = currentNext - 1
	}
	if next < NoOffset {
		next = NoOffset
	}
	replica.next[response.Follower] = next
	return nil
}

// AdvanceHighWatermark recomputes the committed offset from the leader's known
// replication positions. It returns the resulting high watermark.
func (replica *Replica) AdvanceHighWatermark() Offset {
	replica.mu.Lock()
	defer replica.mu.Unlock()
	replica.advanceHighWatermarkLocked()
	return replica.highWatermark
}

func (replica *Replica) appendEntryLocked(entry LogEntry) Offset {
	entry.Offset = replica.log.end() + 1
	entry.Epoch = replica.epoch
	entry = entry.Clone()
	replica.log.append(entry)
	replica.match[replica.id] = entry.Offset
	return entry.Offset
}

func (replica *Replica) advanceHighWatermarkLocked() {
	if replica.role != RoleLeader {
		return
	}
	voters := replica.activeVotersLocked()
	if voters.Empty() {
		return
	}

	offsets := make([]Offset, 0, voters.Len())
	for _, voterID := range voters.IDs() {
		if voterID == replica.id {
			offsets = append(offsets, replica.log.end())
			continue
		}
		offset, exists := replica.match[voterID]
		if !exists {
			offset = NoOffset
		}
		offsets = append(offsets, offset)
	}
	sortOffsets(offsets)
	commit := offsets[len(offsets)-voters.Majority()]
	if commit > replica.log.end() {
		commit = replica.log.end()
	}
	if commit < NoOffset {
		commit = NoOffset
	}
	if replica.removingSelf && replica.removeOffset >= 0 && commit > replica.removeOffset {
		commit = replica.removeOffset
	}
	if commit > replica.highWatermark {
		replica.highWatermark = commit
	}
	if replica.removingSelf && replica.removeOffset >= 0 && replica.highWatermark >= replica.removeOffset {
		replica.resignLocked()
	}
}

func (replica *Replica) resignLocked() {
	replica.role = RoleResigned
	replica.hasLeader = false
	replica.leader = 0
	replica.electionNext = true
	replica.removingSelf = false
	replica.votes = make(map[NodeID]bool)
	replica.match = make(map[NodeID]Offset)
	replica.next = make(map[NodeID]Offset)
	replica.observations = make(map[NodeID]observation)
}

func (replica *Replica) becomeFollowerLocked(epoch Epoch) {
	if epoch > replica.epoch {
		replica.epoch = epoch
		replica.hasVoted = false
		replica.votedFor = 0
	}
	replica.role = replica.roleForConfigLocked()
	replica.hasLeader = false
	replica.leader = 0
	replica.electionNext = false
	replica.removingSelf = false
	replica.votes = make(map[NodeID]bool)
	replica.match = make(map[NodeID]Offset)
	replica.next = make(map[NodeID]Offset)
	replica.observations = make(map[NodeID]observation)
}

func (replica *Replica) maybeBecomeLeaderLocked(voters VoterSet) {
	if replica.role != RoleCandidate {
		return
	}
	if voters.Empty() || len(replica.votes) < voters.Majority() {
		return
	}
	replica.role = RoleLeader
	replica.leader = replica.id
	replica.hasLeader = true
	replica.electionNext = false
	replica.match = make(map[NodeID]Offset)
	replica.next = make(map[NodeID]Offset)
	replica.match[replica.id] = replica.log.end()
	for _, voterID := range voters.IDs() {
		if voterID != replica.id {
			replica.next[voterID] = replica.log.end() + 1
		}
	}
	replica.observations = make(map[NodeID]observation)
	replica.advanceHighWatermarkLocked()
}

func (replica *Replica) roleForConfigLocked() Role {
	if replica.activeVotersLocked().Contains(replica.id) {
		return RoleFollower
	}
	return RoleObserver
}

func (replica *Replica) configAtLocked(offset Offset) VoterSet {
	config := replica.baseVoters
	if replica.snapshot != nil {
		config = replica.snapshot.Voters
	}
	if offset < NoOffset {
		return config.Clone()
	}
	for _, entry := range replica.log.entries {
		if entry.Offset > offset {
			break
		}
		if entry.Type == EntryVotersRecord {
			config = entry.Voters
		}
	}
	return config.Clone()
}

func (replica *Replica) activeVotersLocked() VoterSet {
	return replica.configAtLocked(replica.log.end())
}

func (replica *Replica) latestVoterOffsetLocked() Offset {
	latest := NoOffset
	if replica.snapshot != nil {
		latest = replica.snapshot.VotersOffset
	}
	for _, entry := range replica.log.entries {
		if entry.Type == EntryVotersRecord {
			latest = entry.Offset
		}
	}
	return latest
}

func (replica *Replica) voterOffsetAtLocked(offset Offset) Offset {
	latest := NoOffset
	if replica.snapshot != nil {
		latest = replica.snapshot.VotersOffset
	}
	for _, entry := range replica.log.entries {
		if entry.Offset > offset {
			break
		}
		if entry.Type == EntryVotersRecord {
			latest = entry.Offset
		}
	}
	return latest
}

func (replica *Replica) epochAtLocked(offset Offset) (Epoch, bool) {
	if entry, exists := replica.log.entryAt(offset); exists {
		return entry.Epoch, true
	}
	if replica.snapshot != nil && replica.snapshot.Offset == offset {
		return replica.snapshot.Epoch, true
	}
	return 0, false
}

func (replica *Replica) lastLogEpochLocked() Epoch {
	if entry, exists := replica.log.entryAt(replica.log.end()); exists {
		return entry.Epoch
	}
	if replica.snapshot != nil {
		return replica.snapshot.Epoch
	}
	return 0
}

func candidateLogIsCurrent(candidateOffset Offset, candidateEpoch Epoch, localOffset Offset, localEpoch Epoch) bool {
	if candidateEpoch != localEpoch {
		return candidateEpoch > localEpoch
	}
	return candidateOffset >= localOffset
}
