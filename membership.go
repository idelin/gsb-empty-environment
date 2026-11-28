package raft

import (
	"encoding/json"
)

// Propose appends an application entry to the leader's log.
func (n *Node) Propose(data []byte) (uint64, error) {
	if n.stopped {
		return 0, ErrStopped
	}
	if n.state != StateLeader {
		return 0, ErrNotLeader
	}
	idx := n.appendEntry(Entry{
		Term: n.term,
		Type: EntryNormal,
		Data: append([]byte(nil), data...),
	})
	n.maybeCommit()
	n.broadcastAppend()
	return idx, nil
}

// ProposeConfChange starts a two-phase membership change. The returned index
// is the C_old,new entry. A second change is refused until every entry of the
// first change has committed and the leader has appended C_new.
func (n *Node) ProposeConfChange(cc ConfChange) (uint64, error) {
	if n.stopped {
		return 0, ErrStopped
	}
	if n.state != StateLeader {
		return 0, ErrNotLeader
	}
	if cc.NodeID == None {
		return 0, ErrInvalidConfigChange
	}
	current := n.effectiveConfig()
	if current.IsJoint() {
		return 0, ErrConfigChangeInProgress
	}
	if e, ok := n.latestConfigEntry(); ok && e.Index > n.commitIndex {
		return 0, ErrConfigChangeInProgress
	}

	voters := append([]NodeID(nil), current.OldVoters...)
	learners := append([]NodeID(nil), current.Learners...)
	inVoters := containsID(voters, cc.NodeID)
	inLearners := containsID(learners, cc.NodeID)

	switch cc.Type {
	case ConfChangeAddNode:
		if inVoters {
			return 0, ErrInvalidConfigChange
		}
		if inLearners {
			learners = removeIDs(learners, func(id NodeID) bool { return id == cc.NodeID })
		}
		voters = append(voters, cc.NodeID)
	case ConfChangeRemoveNode:
		if !inVoters && !inLearners {
			return 0, ErrInvalidConfigChange
		}
		voters = removeIDs(voters, func(id NodeID) bool { return id == cc.NodeID })
		learners = removeIDs(learners, func(id NodeID) bool { return id == cc.NodeID })
		if len(voters) == 0 {
			return 0, ErrInvalidConfigChange
		}
	case ConfChangeAddLearnerNode:
		if inVoters || inLearners {
			return 0, ErrInvalidConfigChange
		}
		learners = append(learners, cc.NodeID)
	case ConfChangePromoteLearner:
		if !inLearners || inVoters {
			return 0, ErrInvalidConfigChange
		}
		learners = removeIDs(learners, func(id NodeID) bool { return id == cc.NodeID })
		voters = append(voters, cc.NodeID)
	default:
		return 0, ErrInvalidConfigChange
	}

	target := NewConfiguration(voters, learners)
	joint := JointConfiguration(current.OldVoters, target.OldVoters, target.Learners)
	idx := n.appendEntry(Entry{
		Term: n.term,
		Type: EntryConfChange,
		Data: EncodeConfiguration(joint),
	})
	n.maybeCommit()
	n.broadcastAppend()
	return idx, nil
}

func (n *Node) maybeCommit() {
	if n.state != StateLeader {
		return
	}
	cfg := n.effectiveConfig()
	match := make(map[NodeID]uint64, len(cfg.VoterUnion()))
	for _, id := range cfg.VoterUnion() {
		if id == n.id {
			match[id] = n.log.lastIndex()
			continue
		}
		if p, ok := n.progress[id]; ok {
			match[id] = p.matchIndex
		}
	}
	idx := cfg.QuorumIndex(match)
	if idx <= n.commitIndex {
		return
	}
	term, err := n.log.term(idx)
	if err != nil {
		return
	}
	// A leader may only commit entries from a previous term indirectly, by
	// first committing an entry from its own term (the NoOp appended at
	// election time). Never advance commitIndex on an old-term match alone.
	if term != n.term {
		return
	}
	n.commitIndex = idx
	n.maybeFinalizeConfiguration()
	n.maybeStartReadRounds()
	if n.state == StateLeader {
		// Push the new commit index promptly; otherwise a test/driver that is
		// not ticking heartbeats would observe followers stuck one entry
		// behind.
		n.broadcastAppend()
	}
}

func (n *Node) maybeFinalizeConfiguration() {
	cfg := n.effectiveConfig()
	confIndex := n.log.snapshot.Index
	if e, ok := n.latestConfigEntry(); ok {
		confIndex = e.Index
	}
	if confIndex > n.commitIndex {
		return
	}
	if cfg.IsJoint() {
		if n.state != StateLeader {
			return
		}
		next := cfg.ToNew()
		n.appendEntry(Entry{
			Term: n.term,
			Type: EntryConfChange,
			Data: EncodeConfiguration(next),
		})
		// C_new may be immediately committable (for example on a single-node
		// group). This recursion terminates because C_new is not joint.
		n.maybeCommit()
		return
	}
	if n.state == StateLeader && !cfg.IsVoter(n.id) {
		// The old leader committed a C_new that no longer contains it. It has
		// done all it can and must relinquish leadership immediately.
		n.broadcastAppend()
		n.becomeFollower(n.term, None)
	}
}

// EncodeConfChange serializes a membership request for MsgConfChange.
func EncodeConfChange(cc ConfChange) []byte {
	b, err := json.Marshal(cc)
	if err != nil {
		panic(err)
	}
	return b
}

func decodeConfChange(data []byte, cc *ConfChange) error {
	return json.Unmarshal(data, cc)
}
