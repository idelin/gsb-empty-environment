package zab

import (
	"fmt"
	"math"
	"sync"
)

// BroadcastConfig configures the ordered proposal/ack/commit state machine.
// Quorum zero uses ClusterSize/2+1. The leader itself counts as one durable
// acknowledger after appending its proposal.
type BroadcastConfig struct {
	LeaderID    string
	ClusterSize int
	Quorum      int
}

// QuorumSize validates and normalizes the broadcast quorum.
func (c BroadcastConfig) QuorumSize() (int, error) {
	if c.LeaderID == "" {
		return 0, fmt.Errorf("%w: leader ID is required", ErrInvalidArgument)
	}
	if c.ClusterSize <= 0 {
		return 0, fmt.Errorf("%w: cluster size must be positive", ErrInvalidArgument)
	}
	if c.Quorum == 0 {
		return MajorityQuorum(c.ClusterSize), nil
	}
	if c.Quorum < 1 || c.Quorum > c.ClusterSize {
		return 0, fmt.Errorf("%w: quorum %d outside cluster size %d", ErrInvalidArgument, c.Quorum, c.ClusterSize)
	}
	return c.Quorum, nil
}

// ProposalStatus is the per-ZXID broadcast state.
type ProposalStatus string

const (
	// ProposalPending means PROPOSAL has been assigned and logged but quorum is not yet known.
	ProposalPending ProposalStatus = "PENDING"
	// ProposalCommitted means quorum ACKs were observed and COMMIT was ordered.
	ProposalCommitted ProposalStatus = "COMMITTED"
)

type leaderProposalState struct {
	proposal  ProposalMessage
	acks      map[string]struct{}
	committed bool
	commit    CommitMessage
}

// LeaderBroadcast is the leader-side ordered Broadcast state machine. It does
// not perform networking; callers deliver returned messages and feed ACKs back.
type LeaderBroadcast struct {
	mu               sync.Mutex
	config           BroadcastConfig
	quorum           int
	epoch            uint32
	log              *Log
	nextCounter      uint32
	order            []ZXID
	proposals        map[ZXID]*leaderProposalState
	committedThrough ZXID
}

// NewLeaderBroadcast creates a leader for one Discovery-selected epoch.
func NewLeaderBroadcast(leaderID string, clusterSize int, epoch uint32, log *Log) (*LeaderBroadcast, error) {
	return NewLeaderBroadcastWithConfig(BroadcastConfig{
		LeaderID:    leaderID,
		ClusterSize: clusterSize,
	}, epoch, log)
}

// NewLeaderBroadcastWithQuorum creates a leader with an explicit quorum.
func NewLeaderBroadcastWithQuorum(leaderID string, clusterSize, quorum int, epoch uint32, log *Log) (*LeaderBroadcast, error) {
	return NewLeaderBroadcastWithConfig(BroadcastConfig{
		LeaderID:    leaderID,
		ClusterSize: clusterSize,
		Quorum:      quorum,
	}, epoch, log)
}

// NewLeaderBroadcastWithConfig creates a leader from a full config.
func NewLeaderBroadcastWithConfig(config BroadcastConfig, epoch uint32, log *Log) (*LeaderBroadcast, error) {
	quorum, err := config.QuorumSize()
	if err != nil {
		return nil, err
	}
	if epoch == 0 {
		return nil, fmt.Errorf("%w: broadcast epoch must be positive", ErrInvalidArgument)
	}
	if log == nil {
		return nil, fmt.Errorf("%w: leader log is required", ErrInvalidArgument)
	}

	nextCounter := uint32(1)
	if last, ok := log.Last(); ok && last.ZXID.Epoch() == epoch {
		if last.ZXID.Counter() == math.MaxUint32 {
			nextCounter = 0
		} else {
			nextCounter = last.ZXID.Counter() + 1
		}
	}

	return &LeaderBroadcast{
		config:      config,
		quorum:      quorum,
		epoch:       epoch,
		log:         log,
		nextCounter: nextCounter,
		proposals:   make(map[ZXID]*leaderProposalState),
	}, nil
}

// Epoch returns the leader's current epoch number.
func (b *LeaderBroadcast) Epoch() uint32 {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.epoch
}

// Quorum returns the required ACK count.
func (b *LeaderBroadcast) Quorum() int {
	return b.quorum
}

// CommittedThrough returns the highest ordered committed ZXID.
func (b *LeaderBroadcast) CommittedThrough() ZXID {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.committedThrough
}

// Status returns the status of one proposal.
func (b *LeaderBroadcast) Status(z ZXID) (ProposalStatus, bool) {
	b.mu.Lock()
	defer b.mu.Unlock()
	proposal, ok := b.proposals[z]
	if !ok {
		return "", false
	}
	if proposal.committed {
		return ProposalCommitted, true
	}
	return ProposalPending, true
}

// AckCount returns the number of distinct ACKs for a proposal, including the
// leader's durable local acknowledgement.
func (b *LeaderBroadcast) AckCount(z ZXID) int {
	b.mu.Lock()
	defer b.mu.Unlock()
	proposal, ok := b.proposals[z]
	if !ok {
		return 0
	}
	return len(proposal.acks)
}

// Propose assigns the next ordered ZXID in the current epoch, appends it to
// the leader log, records the leader's local ACK, and returns the PROPOSAL
// message. If the local quorum is already satisfied (for example a one-node
// cluster), the returned commits contain the ordered COMMIT messages.
func (b *LeaderBroadcast) Propose(payload []byte) (ProposalMessage, []CommitMessage, error) {
	b.mu.Lock()
	defer b.mu.Unlock()

	if b.nextCounter == 0 {
		return ProposalMessage{}, nil, ErrCounterOverflow
	}
	z := NewZXID(b.epoch, b.nextCounter)
	if b.nextCounter == math.MaxUint32 {
		b.nextCounter = 0
	} else {
		b.nextCounter++
	}

	entry := Entry{ZXID: z, Payload: cloneBytes(payload)}
	if err := b.log.Append(entry); err != nil {
		return ProposalMessage{}, nil, err
	}

	proposal := ProposalMessage{ZXID: z, Payload: cloneBytes(payload)}
	state := &leaderProposalState{
		proposal: proposal,
		acks:     map[string]struct{}{b.config.LeaderID: {}},
	}
	b.proposals[z] = state
	b.order = append(b.order, z)

	commits, err := b.evaluateCommitsLocked()
	if err != nil {
		return ProposalMessage{}, nil, err
	}
	return proposal, commits, nil
}

// HandleAck records a follower ACK. Once the contiguous proposal prefix has a
// quorum, it commits in ZXID order and returns the new COMMIT messages.
// Retrying an ACK for an already committed proposal returns its COMMIT.
func (b *LeaderBroadcast) HandleAck(ack AckMessage) ([]CommitMessage, error) {
	b.mu.Lock()
	defer b.mu.Unlock()

	if ack.NodeID == "" {
		return nil, fmt.Errorf("%w: ack requires NodeID", ErrInvalidArgument)
	}
	if ack.ZXID.Epoch() != b.epoch {
		return nil, fmt.Errorf("%w: ack %s belongs to epoch %d, leader epoch %d", ErrStaleEpoch, ack.ZXID, ack.ZXID.Epoch(), b.epoch)
	}
	state, ok := b.proposals[ack.ZXID]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrUnknownProposal, ack.ZXID)
	}
	if state.committed {
		return []CommitMessage{state.commit}, nil
	}
	state.acks[ack.NodeID] = struct{}{}
	return b.evaluateCommitsLocked()
}

// evaluateCommitsLocked commits only the contiguous ordered prefix. Later
// proposals cannot commit ahead of an earlier proposal that lacks quorum.
func (b *LeaderBroadcast) evaluateCommitsLocked() ([]CommitMessage, error) {
	var commits []CommitMessage
	for _, z := range b.order {
		state := b.proposals[z]
		if state.committed {
			continue
		}
		if len(state.acks) < b.quorum {
			break
		}
		if err := b.log.CommitThrough(z); err != nil {
			return nil, err
		}
		state.committed = true
		state.commit = CommitMessage{ZXID: z}
		b.committedThrough = z
		commits = append(commits, state.commit)
	}
	return commits, nil
}

// FollowerBroadcast is the follower-side Broadcast state machine. It accepts
// only proposals and commits for its current epoch and applies ordered commit
// boundaries to its log.
type FollowerBroadcast struct {
	mu    sync.Mutex
	id    string
	epoch uint32
	log   *Log
}

// NewFollowerBroadcast creates a follower for the current synchronized epoch.
func NewFollowerBroadcast(id string, epoch uint32, log *Log) (*FollowerBroadcast, error) {
	if id == "" {
		return nil, fmt.Errorf("%w: follower ID is required", ErrInvalidArgument)
	}
	if epoch == 0 {
		return nil, fmt.Errorf("%w: follower epoch must be positive", ErrInvalidArgument)
	}
	if log == nil {
		return nil, fmt.Errorf("%w: follower log is required", ErrInvalidArgument)
	}
	return &FollowerBroadcast{id: id, epoch: epoch, log: log}, nil
}

// ID returns the follower node ID.
func (f *FollowerBroadcast) ID() string { return f.id }

// Epoch returns the follower's current accepted epoch.
func (f *FollowerBroadcast) Epoch() uint32 {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.epoch
}

// HandleProposal appends a proposal after durable acceptance and returns its
// ACK. Messages from any older epoch are rejected before touching the log.
func (f *FollowerBroadcast) HandleProposal(proposal ProposalMessage) (AckMessage, error) {
	f.mu.Lock()
	defer f.mu.Unlock()

	if proposal.ZXID.Epoch() != f.epoch {
		return AckMessage{}, fmt.Errorf("%w: proposal %s epoch %d does not match current epoch %d", ErrStaleEpoch, proposal.ZXID, proposal.ZXID.Epoch(), f.epoch)
	}
	if err := f.log.Append(proposal.Entry()); err != nil {
		return AckMessage{}, err
	}
	return AckMessage{NodeID: f.id, ZXID: proposal.ZXID}, nil
}

// HandleCommit applies an ordered COMMIT boundary. Epoch mismatches are rejected.
func (f *FollowerBroadcast) HandleCommit(commit CommitMessage) error {
	f.mu.Lock()
	defer f.mu.Unlock()

	if commit.ZXID.Epoch() != f.epoch {
		return fmt.Errorf("%w: commit %s epoch %d does not match current epoch %d", ErrStaleEpoch, commit.ZXID, commit.ZXID.Epoch(), f.epoch)
	}
	return f.log.CommitThrough(commit.ZXID)
}
