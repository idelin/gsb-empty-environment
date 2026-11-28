package raft

import (
	"math/rand"
	"sort"
)

// Config configures a single Raft node.
type Config struct {
	// ID must be non-zero and unique in the group.
	ID NodeID
	// Peers is the initial voting configuration (C_old at bootstrap).
	Peers []NodeID
	// Voters is accepted as an alias for Peers.
	Voters []NodeID
	// Learners are initial non-voting members.
	Learners []NodeID

	// ElectionTick is the base election timeout in logical ticks.
	ElectionTick int
	// HeartbeatTick is the heartbeat interval in logical ticks.
	HeartbeatTick int

	// PreVote enables the non-term-incrementing pre-election phase.
	PreVote bool
	// EnablePreVote is an alias for PreVote.
	EnablePreVote bool
	// CheckQuorum makes a leader step down when it cannot reach a quorum of
	// the current configuration.
	CheckQuorum bool
	// EnableCheckQuorum is an alias for CheckQuorum.
	EnableCheckQuorum bool

	// DeterministicElectionTimeout disables randomized election timeouts.
	// Randomized timeouts are the default to break split votes.
	DeterministicElectionTimeout bool
	// RandSeed seeds the election-timeout PRNG. A deterministic per-node seed
	// is used when zero.
	RandSeed int64

	// MaxSizePerMsg bounds the approximate payload of an AppendEntries batch.
	MaxSizePerMsg uint64
}

type progress struct {
	nextIndex  uint64
	matchIndex uint64
}

type readRequest struct {
	index uint64
	ctx   []byte
	from  NodeID
}

type readRound struct {
	id      uint64
	index   uint64
	ctx     []byte
	from    NodeID
	config  Configuration
	version uint64
	granted map[NodeID]bool
}

type localRead struct {
	index uint64
	ctx   []byte
}

// Node is one deterministic Raft state machine. It performs no I/O and owns
// no goroutines. A driver moves Messages returned by Ready between Nodes,
// persists entries, applies committed entries, and calls Advance.
type Node struct {
	cfg Config
	id  NodeID

	state State
	term  uint64
	vote  NodeID
	lead  NodeID

	log          raftLog
	commitIndex  uint64
	appliedIndex uint64
	persisted    uint64

	tick             uint64
	electionElapsed  int
	heartbeatElapsed int
	electionTimeout  int
	rand             *rand.Rand

	votes        map[NodeID]bool
	campaignTerm uint64
	progress     map[NodeID]*progress
	lastActive   map[NodeID]uint64

	lastLeaderContact uint64
	noopIndex         uint64
	configVersion     uint64

	msgs            []Message
	pendingSnapshot *Snapshot
	readyReadStates []ReadState
	lastReady       Ready

	lastSoft SoftState
	lastHard HardState

	readSeq      uint64
	pendingReads []readRequest
	readRounds   map[uint64]*readRound
	releaseLocal []localRead
	readStateBuf []ReadState
	stopped      bool
}

// NewNode constructs a follower. IDs must be non-zero.
func NewNode(cfg Config) *Node {
	cfg.PreVote = cfg.PreVote || cfg.EnablePreVote
	cfg.CheckQuorum = cfg.CheckQuorum || cfg.EnableCheckQuorum
	if cfg.ElectionTick <= 0 {
		cfg.ElectionTick = 10
	}
	if cfg.HeartbeatTick <= 0 {
		cfg.HeartbeatTick = 1
	}
	if cfg.HeartbeatTick > cfg.ElectionTick {
		cfg.HeartbeatTick = cfg.ElectionTick
	}
	if cfg.MaxSizePerMsg == 0 {
		cfg.MaxSizePerMsg = 1 << 20
	}
	peers := cfg.Peers
	if len(peers) == 0 {
		peers = cfg.Voters
	}
	if len(peers) == 0 {
		peers = []NodeID{cfg.ID}
	}
	conf := NewConfiguration(peers, cfg.Learners)
	seed := cfg.RandSeed
	if seed == 0 {
		seed = int64(cfg.ID)*6364136223846793005 + 1442695040888963407
	}
	n := &Node{
		cfg:        cfg,
		id:         cfg.ID,
		state:      StateFollower,
		log:        newLog(conf),
		votes:      make(map[NodeID]bool),
		progress:   make(map[NodeID]*progress),
		lastActive: make(map[NodeID]uint64),
		readRounds: make(map[uint64]*readRound),
		rand:       rand.New(rand.NewSource(seed)),
		lastSoft:   SoftState{Lead: None, State: StateFollower},
	}
	n.resetElectionTimeout()
	return n
}

// NewRaft is an alias for NewNode.
func NewRaft(cfg Config) *Node { return NewNode(cfg) }

// New is an alias for NewNode.
func New(cfg Config) *Node { return NewNode(cfg) }

// Raft is an alias for Node.
type Raft = Node

// ID returns the node identifier.
func (n *Node) ID() NodeID { return n.id }

// Term returns the current term.
func (n *Node) Term() uint64 { return n.term }

// State returns the current role.
func (n *Node) State() State { return n.state }

// Lead returns the known leader, or None.
func (n *Node) Lead() NodeID { return n.lead }

// IsLeader reports whether the node is leader.
func (n *Node) IsLeader() bool { return n.state == StateLeader }

// CommitIndex returns the highest committed log index.
func (n *Node) CommitIndex() uint64 { return n.commitIndex }

// AppliedIndex returns the highest index handed to the state machine.
func (n *Node) AppliedIndex() uint64 { return n.appliedIndex }

// LastIndex returns the highest log index.
func (n *Node) LastIndex() uint64 { return n.log.lastIndex() }

// SnapshotIndex returns the index covered by the local snapshot.
func (n *Node) SnapshotIndex() uint64 { return n.log.snapshot.Index }

// Snapshot returns a copy of the local snapshot, including the configuration
// effective at the snapshot index.
func (n *Node) Snapshot() Snapshot { return n.log.snapshot.Clone() }

// Configuration returns the configuration effective at the end of the log.
func (n *Node) Configuration() Configuration { return n.effectiveConfig() }

// CommittedConfiguration returns the configuration effective at commitIndex.
func (n *Node) CommittedConfiguration() Configuration { return n.configAt(n.commitIndex) }

// Progress returns a copy of a peer's replication progress.
func (n *Node) Progress(id NodeID) (nextIndex, matchIndex uint64, ok bool) {
	p, ok := n.progress[id]
	if !ok {
		return 0, 0, false
	}
	return p.nextIndex, p.matchIndex, true
}

// Stop makes all subsequent operations fail.
func (n *Node) Stop() { n.stopped = true }

// Tick advances the logical clock by one tick.
func (n *Node) Tick() {
	if n.stopped {
		return
	}
	n.tick++
	switch n.state {
	case StateLeader:
		n.heartbeatElapsed++
		n.electionElapsed++
		if n.cfg.CheckQuorum && n.electionElapsed >= n.electionTimeout {
			n.electionElapsed = 0
			if !n.hasActiveQuorum() {
				n.becomeFollower(n.term, None)
				n.resetElectionTimeout()
				return
			}
		}
		if n.heartbeatElapsed >= n.cfg.HeartbeatTick {
			n.heartbeatElapsed = 0
			n.broadcastHeartbeat(nil)
			ids := make([]uint64, 0, len(n.readRounds))
			for id := range n.readRounds {
				ids = append(ids, id)
			}
			sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
			for _, id := range ids {
				if round, ok := n.readRounds[id]; ok {
					n.sendReadHeartbeats(round)
				}
			}
		}
	default:
		n.electionElapsed++
		if n.electionElapsed >= n.electionTimeout {
			n.campaign()
		}
	}
}

// Step injects one message into the state machine.
func (n *Node) Step(m Message) error {
	if n.stopped {
		return ErrStopped
	}
	if m.To != None && m.To != n.id {
		return nil
	}
	if m.From == None {
		m.From = n.id
	}

	// PreVote and ReadIndex are deliberately excluded: a PreVote probe must
	// never cause a term increase, and forwarding a read does not carry
	// election authority.
	if termBearing(m.Type) && m.Term > n.term {
		n.becomeFollower(m.Term, None)
	}

	switch m.Type {
	case MsgHup:
		n.campaign()
	case MsgPreVote:
		n.handlePreVote(m)
	case MsgPreVoteResp:
		n.handlePreVoteResp(m)
	case MsgVote:
		n.handleVote(m)
	case MsgVoteResp:
		n.handleVoteResp(m)
	case MsgApp:
		n.handleAppend(m)
	case MsgAppResp:
		n.handleAppendResp(m)
	case MsgHeartbeat:
		n.handleHeartbeat(m)
	case MsgHeartbeatResp:
		n.handleHeartbeatResp(m)
	case MsgSnap:
		n.handleSnapshot(m)
	case MsgSnapResp:
		n.handleSnapshotResp(m)
	case MsgReadIndex:
		n.handleReadIndexRequest(m)
	case MsgReadIndexResp:
		n.handleReadIndexResponse(m)
	case MsgPropose:
		data := m.Context
		if len(m.Entries) > 0 {
			data = m.Entries[0].Data
		}
		if _, err := n.Propose(data); err != nil {
			return err
		}
	case MsgConfChange:
		var cc ConfChange
		data := m.Context
		if len(m.Entries) > 0 {
			data = m.Entries[0].Data
		}
		if err := decodeConfChange(data, &cc); err != nil {
			return err
		}
		if _, err := n.ProposeConfChange(cc); err != nil {
			return err
		}
	default:
		return ErrProposalDropped
	}
	return nil
}

// Ready snapshots all pending output for one drive-loop iteration.
func (n *Node) Ready() Ready {
	n.releaseLocalReads()

	base := n.appliedIndex
	if n.pendingSnapshot != nil && n.pendingSnapshot.Index > base {
		base = n.pendingSnapshot.Index
	}
	var committed []Entry
	if n.commitIndex > base {
		committed = n.log.slice(base+1, n.commitIndex+1)
	}
	var unstable []Entry
	if n.log.lastIndex() > n.persisted {
		unstable = n.log.slice(n.persisted+1, n.log.lastIndex()+1)
	}

	hard := HardState{Term: n.term, Vote: n.vote, Commit: n.commitIndex}
	soft := SoftState{Lead: n.lead, State: n.state, RaftState: n.state}
	var softPtr *SoftState
	if soft != n.lastSoft {
		s := soft
		softPtr = &s
		n.lastSoft = soft
	}

	rd := Ready{
		Messages:         n.msgs,
		Entries:          unstable,
		CommittedEntries: committed,
		Snapshot:         n.pendingSnapshot,
		HardState:        hard,
		SoftState:        softPtr,
		ReadStates:       n.readyReadStates,
		MustSync: n.term != n.lastHard.Term || n.vote != n.lastHard.Vote ||
			n.commitIndex != n.lastHard.Commit || len(unstable) > 0 || n.pendingSnapshot != nil,
	}
	n.msgs = nil
	n.pendingSnapshot = nil
	n.readyReadStates = nil
	n.lastHard = hard
	n.lastReady = rd
	return rd
}

// Advance acknowledges a Ready. Passing the Ready is optional; when omitted
// the most recently returned Ready is used.
func (n *Node) Advance(rd ...Ready) {
	var r Ready
	if len(rd) > 0 {
		r = rd[0]
	} else {
		r = n.lastReady
	}
	if r.Snapshot != nil {
		if r.Snapshot.Index > n.appliedIndex {
			n.appliedIndex = r.Snapshot.Index
		}
		if r.Snapshot.Index > n.commitIndex {
			n.commitIndex = r.Snapshot.Index
		}
		if r.Snapshot.Index > n.persisted {
			n.persisted = r.Snapshot.Index
		}
	}
	for _, e := range r.Entries {
		if e.Index > n.persisted {
			n.persisted = e.Index
		}
	}
	for _, e := range r.CommittedEntries {
		if e.Index > n.appliedIndex {
			n.appliedIndex = e.Index
		}
	}
	if n.persisted > n.log.lastIndex() {
		n.persisted = n.log.lastIndex()
	}
	n.lastReady = Ready{}
	n.releaseLocalReads()
}

// ReportUnreachable is a hint that replication to id should be retried.
func (n *Node) ReportUnreachable(id NodeID) {
	if n.state != StateLeader || id == n.id {
		return
	}
	if p, ok := n.progress[id]; ok {
		if p.nextIndex > 1 {
			p.nextIndex--
		}
		n.sendAppend(id)
	}
}

func termBearing(t MsgType) bool {
	switch t {
	case MsgVote, MsgVoteResp, MsgApp, MsgAppResp, MsgHeartbeat,
		MsgHeartbeatResp, MsgSnap, MsgSnapResp:
		return true
	default:
		return false
	}
}

func (n *Node) resetElectionTimeout() {
	base := n.cfg.ElectionTick
	if base < 1 {
		base = 1
	}
	if n.cfg.DeterministicElectionTimeout {
		n.electionTimeout = base
	} else {
		n.electionTimeout = base + n.rand.Intn(base)
	}
}

func (n *Node) leaseValid() bool {
	if n.lead == None {
		return false
	}
	return n.tick-n.lastLeaderContact < uint64(n.electionTimeout)
}

func (n *Node) promotable() bool {
	cfg := n.effectiveConfig()
	return cfg.IsVoter(n.id) && !cfg.IsLearner(n.id)
}

func (n *Node) appendEntry(e Entry) uint64 {
	if e.Term == 0 {
		e.Term = n.term
	}
	n.log.append(e)
	idx := n.log.lastIndex()
	if e.Type == EntryConfChange {
		n.configVersion++
		if n.state == StateLeader {
			if cfg, err := DecodeConfiguration(e.Data); err == nil {
				for _, id := range cfg.VoterUnion() {
					if _, ok := n.lastActive[id]; !ok {
						n.lastActive[id] = n.tick
					}
				}
			}
		}
	}
	return idx
}

func (n *Node) latestConfigEntry() (Entry, bool) {
	for i := n.log.lastIndex(); i > n.log.snapshot.Index; i-- {
		e, ok := n.log.entryAt(i)
		if !ok {
			break
		}
		if e.Type == EntryConfChange {
			return e, true
		}
	}
	return Entry{}, false
}

func (n *Node) effectiveConfig() Configuration {
	if e, ok := n.latestConfigEntry(); ok {
		if cfg, err := DecodeConfiguration(e.Data); err == nil {
			return cfg
		}
	}
	return n.log.snapshot.Conf.Clone()
}

func (n *Node) configAt(index uint64) Configuration {
	if index > n.log.lastIndex() {
		index = n.log.lastIndex()
	}
	for i := index; i > n.log.snapshot.Index; i-- {
		e, ok := n.log.entryAt(i)
		if !ok {
			break
		}
		if e.Type == EntryConfChange {
			if cfg, err := DecodeConfiguration(e.Data); err == nil {
				return cfg
			}
		}
	}
	return n.log.snapshot.Conf.Clone()
}

func (n *Node) hasActiveQuorum() bool {
	cfg := n.effectiveConfig()
	active := make(map[NodeID]bool)
	now := n.tick
	timeout := uint64(n.electionTimeout)
	for _, id := range cfg.VoterUnion() {
		if id == n.id {
			active[id] = true
			continue
		}
		if now-n.lastActive[id] < timeout {
			active[id] = true
		}
	}
	return cfg.Quorum(active)
}

func (n *Node) send(m Message) {
	if m.From == None {
		m.From = n.id
	}
	n.msgs = append(n.msgs, m)
}

func (n *Node) broadcastAppend() {
	cfg := n.effectiveConfig()
	for _, id := range cfg.ReplicationSet() {
		if id != n.id {
			n.sendAppend(id)
		}
	}
}

func (n *Node) broadcastHeartbeat(ctx []byte) {
	cfg := n.effectiveConfig()
	for _, id := range cfg.ReplicationSet() {
		if id == n.id {
			continue
		}
		n.send(Message{
			Type:    MsgHeartbeat,
			From:    n.id,
			To:      id,
			Term:    n.term,
			Commit:  n.commitIndex,
			Context: append([]byte(nil), ctx...),
		})
	}
}

func (n *Node) releaseLocalReads() {
	if len(n.releaseLocal) == 0 {
		return
	}
	keep := n.releaseLocal[:0]
	for _, r := range n.releaseLocal {
		if n.appliedIndex >= r.index {
			n.readStateBuf = append(n.readStateBuf, ReadState{
				Index:      r.index,
				RequestCtx: append([]byte(nil), r.ctx...),
				Context:    append([]byte(nil), r.ctx...),
			})
		} else {
			keep = append(keep, r)
		}
	}
	n.releaseLocal = keep
	if len(n.readStateBuf) > 0 {
		n.readyReadStates = append(n.readyReadStates, n.readStateBuf...)
		n.readStateBuf = nil
	}
}

func (n *Node) queueLocalRead(index uint64, ctx []byte) {
	n.releaseLocal = append(n.releaseLocal, localRead{
		index: index,
		ctx:   append([]byte(nil), ctx...),
	})
}

func (n *Node) cancelAllReads() {
	n.pendingReads = nil
	n.readRounds = make(map[uint64]*readRound)
}

func (n *Node) committedCurrentTerm() bool {
	if n.noopIndex == 0 || n.commitIndex < n.noopIndex {
		return false
	}
	if n.noopIndex <= n.log.snapshot.Index {
		return true
	}
	t, err := n.log.term(n.noopIndex)
	return err == nil && t == n.term
}

func (n *Node) sortedVoteCount() []NodeID {
	out := make([]NodeID, 0, len(n.votes))
	for id, granted := range n.votes {
		if granted {
			out = append(out, id)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}
