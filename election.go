package raft

func (n *Node) becomeFollower(term uint64, lead NodeID) {
	if term < n.term {
		term = n.term
	}
	if term > n.term {
		n.term = term
		n.vote = None
	}
	wasLeader := n.state == StateLeader
	n.state = StateFollower
	n.lead = lead
	n.heartbeatElapsed = 0
	n.electionElapsed = 0
	n.resetElectionTimeout()
	if wasLeader {
		n.cancelAllReads()
	}
}

func (n *Node) becomePreCandidate() {
	n.state = StatePreCandidate
	n.lead = None
	n.campaignTerm = n.term + 1
	n.votes = make(map[NodeID]bool)
	if n.effectiveConfig().IsVoter(n.id) {
		n.votes[n.id] = true
	}
	n.electionElapsed = 0
	n.heartbeatElapsed = 0
	n.resetElectionTimeout()
}

func (n *Node) becomeCandidate() {
	if n.campaignTerm <= n.term {
		n.campaignTerm = n.term + 1
	}
	n.term = n.campaignTerm
	n.state = StateCandidate
	n.lead = None
	n.vote = n.id
	n.votes = make(map[NodeID]bool)
	if n.effectiveConfig().IsVoter(n.id) {
		n.votes[n.id] = true
	}
	n.electionElapsed = 0
	n.heartbeatElapsed = 0
	n.resetElectionTimeout()
	n.broadcastVote()
	if n.effectiveConfig().Quorum(n.votes) {
		n.becomeLeader()
	}
}

func (n *Node) becomeLeader() {
	n.state = StateLeader
	n.lead = n.id
	n.vote = n.id
	n.electionElapsed = 0
	n.heartbeatElapsed = 0
	n.campaignTerm = 0
	n.resetElectionTimeout()
	n.cancelAllReads()

	cfg := n.effectiveConfig()
	n.progress = make(map[NodeID]*progress)
	n.lastActive = make(map[NodeID]uint64)
	for _, id := range cfg.ReplicationSet() {
		n.progress[id] = &progress{nextIndex: n.log.lastIndex() + 1}
		if id == n.id {
			n.lastActive[id] = n.tick
		} else if cfg.IsVoter(id) {
			// Grace period: the leader gets one election timeout to hear
			// from peers before CheckQuorum can remove it.
			n.lastActive[id] = n.tick
		}
	}

	n.noopIndex = n.appendEntry(Entry{Term: n.term, Type: EntryNoOp})
	n.maybeFinalizeConfiguration()
	n.maybeCommit()
	n.broadcastAppend()
}

func (n *Node) campaign() {
	if n.stopped || n.state == StateLeader {
		return
	}
	if !n.promotable() {
		n.electionElapsed = 0
		n.resetElectionTimeout()
		return
	}
	if n.cfg.PreVote {
		n.becomePreCandidate()
		if n.effectiveConfig().Quorum(n.votes) {
			n.becomeCandidate()
			return
		}
		n.broadcastPreVote()
		return
	}
	n.becomeCandidate()
}

func (n *Node) broadcastPreVote() {
	cfg := n.effectiveConfig()
	for _, id := range cfg.VoterUnion() {
		if id == n.id {
			continue
		}
		n.send(Message{
			Type:    MsgPreVote,
			From:    n.id,
			To:      id,
			Term:    n.campaignTerm,
			LogTerm: n.log.lastTerm(),
			Index:   n.log.lastIndex(),
		})
	}
}

func (n *Node) broadcastVote() {
	cfg := n.effectiveConfig()
	for _, id := range cfg.VoterUnion() {
		if id == n.id {
			continue
		}
		n.send(Message{
			Type:    MsgVote,
			From:    n.id,
			To:      id,
			Term:    n.term,
			LogTerm: n.log.lastTerm(),
			Index:   n.log.lastIndex(),
		})
	}
}

func (n *Node) handlePreVote(m Message) {
	grant := false
	reasonTerm := n.term
	switch {
	case m.Term < n.term:
		// Reject without touching the local term.
	case m.Term <= n.term:
		// A pre-vote is always for a strictly newer prospective term.
	case n.state == StateLeader:
		// A live leader refuses to be displaced by a probe.
	case n.leaseValid():
		// The leader's heartbeat lease is still valid. This is the key
		// protection against a partitioned node disrupting the term.
	case !n.effectiveConfig().IsVoter(n.id):
		// Learners do not vote.
	case !n.logUpToDate(m.LogTerm, m.Index):
	default:
		grant = true
	}
	if m.Term > reasonTerm {
		reasonTerm = m.Term
	}
	n.send(Message{
		Type:    MsgPreVoteResp,
		From:    n.id,
		To:      m.From,
		Term:    reasonTerm,
		Reject:  !grant,
		Context: append([]byte(nil), m.Context...),
	})
}

func (n *Node) handlePreVoteResp(m Message) {
	if n.state != StatePreCandidate {
		return
	}
	if m.Term > n.campaignTerm {
		if m.Term > n.term {
			n.becomeFollower(m.Term, None)
		}
		return
	}
	if m.Term < n.campaignTerm || m.Reject {
		return
	}
	n.votes[m.From] = true
	if n.effectiveConfig().Quorum(n.votes) {
		n.becomeCandidate()
	}
}

func (n *Node) handleVote(m Message) {
	grant := false
	if m.Term == n.term &&
		(n.vote == None || n.vote == m.From) &&
		n.logUpToDate(m.LogTerm, m.Index) {
		grant = true
		n.vote = m.From
		n.lead = None
		n.electionElapsed = 0
		n.resetElectionTimeout()
	}
	n.send(Message{
		Type:   MsgVoteResp,
		From:   n.id,
		To:     m.From,
		Term:   n.term,
		Reject: !grant,
	})
}

func (n *Node) handleVoteResp(m Message) {
	if n.state != StateCandidate {
		return
	}
	if m.Term < n.term {
		return
	}
	if m.Reject {
		return
	}
	n.votes[m.From] = true
	if n.effectiveConfig().Quorum(n.votes) {
		n.becomeLeader()
	}
}

func (n *Node) logUpToDate(lastTerm, lastIndex uint64) bool {
	myTerm := n.log.lastTerm()
	if lastTerm != myTerm {
		return lastTerm > myTerm
	}
	return lastIndex >= n.log.lastIndex()
}
