package raft

func (n *Node) sendAppend(to NodeID) {
	if n.state != StateLeader || to == n.id {
		return
	}
	p, ok := n.progress[to]
	if !ok {
		p = &progress{nextIndex: n.log.lastIndex() + 1}
		n.progress[to] = p
	}
	if p.nextIndex < 1 {
		p.nextIndex = 1
	}
	if p.nextIndex <= n.log.snapshot.Index {
		n.sendSnapshot(to)
		return
	}
	prevIndex := p.nextIndex - 1
	prevTerm, err := n.log.term(prevIndex)
	if err != nil {
		if err == ErrCompacted {
			n.sendSnapshot(to)
			return
		}
		prevTerm = 0
	}

	hi := p.nextIndex
	size := uint64(0)
	for hi <= n.log.lastIndex() {
		e, _ := n.log.entryAt(hi)
		nextSize := size + uint64(len(e.Data)) + 16
		if hi > p.nextIndex && nextSize > n.cfg.MaxSizePerMsg {
			break
		}
		size = nextSize
		hi++
	}
	n.send(Message{
		Type:    MsgApp,
		From:    n.id,
		To:      to,
		Term:    n.term,
		LogTerm: prevTerm,
		Index:   prevIndex,
		Entries: n.log.slice(p.nextIndex, hi),
		Commit:  n.commitIndex,
	})
}

func (n *Node) sendSnapshot(to NodeID) {
	if n.log.snapshot.Index == 0 {
		return
	}
	snap := n.log.snapshot.Clone()
	n.send(Message{
		Type:     MsgSnap,
		From:     n.id,
		To:       to,
		Term:     n.term,
		Index:    snap.Index,
		Snapshot: &snap,
	})
}

func (n *Node) handleAppend(m Message) {
	if m.Term < n.term {
		n.send(Message{
			Type:    MsgAppResp,
			From:    n.id,
			To:      m.From,
			Term:    n.term,
			Index:   m.Index,
			Reject:  true,
			Context: append([]byte(nil), m.Context...),
		})
		return
	}
	if n.state != StateFollower {
		n.becomeFollower(m.Term, m.From)
	}
	n.lead = m.From
	n.lastLeaderContact = n.tick
	n.electionElapsed = 0

	if m.Index > n.log.lastIndex() {
		n.send(Message{
			Type:       MsgAppResp,
			From:       n.id,
			To:         m.From,
			Term:       n.term,
			Index:      m.Index,
			Reject:     true,
			RejectHint: n.log.lastIndex() + 1,
			Context:    append([]byte(nil), m.Context...),
		})
		return
	}
	if m.Index >= n.log.snapshot.Index && !n.log.matchTerm(m.Index, m.LogTerm) {
		hint := n.conflictHint(m.Index)
		n.send(Message{
			Type:       MsgAppResp,
			From:       n.id,
			To:         m.From,
			Term:       n.term,
			Index:      m.Index,
			Reject:     true,
			RejectHint: hint,
			Context:    append([]byte(nil), m.Context...),
		})
		return
	}

	start := m.Index + 1
	if start < n.log.snapshot.Index+1 {
		start = n.log.snapshot.Index + 1
	}
	for i := 0; i < len(m.Entries); i++ {
		idx := m.Index + 1 + uint64(i)
		if idx < start {
			continue
		}
		if idx <= n.commitIndex {
			existing, ok := n.log.entryAt(idx)
			if ok && existing.Term != m.Entries[i].Term {
				n.send(Message{
					Type:       MsgAppResp,
					From:       n.id,
					To:         m.From,
					Term:       n.term,
					Index:      n.commitIndex,
					Reject:     true,
					RejectHint: n.commitIndex + 1,
					Context:    append([]byte(nil), m.Context...),
				})
				return
			}
			continue
		}
		existing, ok := n.log.entryAt(idx)
		if ok {
			if existing.Term == m.Entries[i].Term {
				continue
			}
			n.log.truncateFrom(idx)
			if n.persisted >= idx {
				n.persisted = idx - 1
			}
			n.configVersion++
		}
		n.log.append(m.Entries[i:]...)
		for _, e := range m.Entries[i:] {
			if e.Type == EntryConfChange {
				n.configVersion++
				break
			}
		}
		break
	}

	// Only entries covered by this AppendEntries are proven to match the
	// leader. Capping the commit index here prevents committing a divergent
	// suffix the follower may still have beyond this batch.
	lastMatched := m.Index + uint64(len(m.Entries))
	if lastMatched < n.log.snapshot.Index {
		lastMatched = n.log.snapshot.Index
	}
	if m.Commit > n.commitIndex {
		commit := m.Commit
		if commit > lastMatched {
			commit = lastMatched
		}
		if commit > n.commitIndex {
			n.commitIndex = commit
		}
	}
	if n.commitIndex < n.log.snapshot.Index {
		n.commitIndex = n.log.snapshot.Index
	}

	n.send(Message{
		Type:    MsgAppResp,
		From:    n.id,
		To:      m.From,
		Term:    n.term,
		Index:   lastMatched,
		Context: append([]byte(nil), m.Context...),
	})
}

func (n *Node) conflictHint(index uint64) uint64 {
	if index > n.log.lastIndex() {
		return n.log.lastIndex() + 1
	}
	if index <= n.log.snapshot.Index {
		return n.log.snapshot.Index
	}
	conflictTerm, err := n.log.term(index)
	if err != nil {
		return n.log.lastIndex() + 1
	}
	hint := index
	for hint > n.log.snapshot.Index+1 {
		t, err := n.log.term(hint - 1)
		if err != nil || t != conflictTerm {
			break
		}
		hint--
	}
	return hint
}

func (n *Node) handleAppendResp(m Message) {
	if n.state != StateLeader || m.Term != n.term {
		return
	}
	n.lastActive[m.From] = n.tick
	p, ok := n.progress[m.From]
	if !ok {
		p = &progress{nextIndex: n.log.lastIndex() + 1}
		n.progress[m.From] = p
	}
	if m.Reject {
		hint := m.RejectHint
		if hint == 0 {
			hint = m.Index
		}
		if hint < 1 {
			hint = 1
		}
		if hint < p.nextIndex {
			p.nextIndex = hint
		} else if p.nextIndex > 1 {
			p.nextIndex--
		}
		if p.nextIndex <= n.log.snapshot.Index {
			n.sendSnapshot(m.From)
		} else {
			n.sendAppend(m.From)
		}
		return
	}
	if m.Index > n.log.lastIndex() {
		m.Index = n.log.lastIndex()
	}
	if m.Index > p.matchIndex {
		p.matchIndex = m.Index
	}
	if m.Index+1 > p.nextIndex {
		p.nextIndex = m.Index + 1
	}
	n.maybeCommit()
	if n.state != StateLeader {
		return
	}
	if p.nextIndex <= n.log.lastIndex() {
		n.sendAppend(m.From)
	}
}

func (n *Node) handleHeartbeat(m Message) {
	if m.Term < n.term {
		n.send(Message{
			Type:    MsgHeartbeatResp,
			From:    n.id,
			To:      m.From,
			Term:    n.term,
			Context: append([]byte(nil), m.Context...),
		})
		return
	}
	if n.state != StateFollower {
		n.becomeFollower(m.Term, m.From)
	}
	n.lead = m.From
	n.lastLeaderContact = n.tick
	n.electionElapsed = 0
	// A heartbeat carries no log-matching proof. Advancing commitIndex from
	// it would let a follower commit a divergent uncommitted entry at the
	// same index (for example a stale C_old,new replaced by a new leader's
	// NoOp). Commit advances only through a successful AppendEntries match.
	n.send(Message{
		Type:    MsgHeartbeatResp,
		From:    n.id,
		To:      m.From,
		Term:    n.term,
		Index:   n.log.lastIndex(),
		Context: append([]byte(nil), m.Context...),
	})
}

func (n *Node) handleHeartbeatResp(m Message) {
	if n.state != StateLeader || m.Term != n.term {
		return
	}
	n.lastActive[m.From] = n.tick
	n.confirmReadHeartbeat(m.From, m.Context)
	if p, ok := n.progress[m.From]; ok {
		// The heartbeat response reports the follower's last log index. If
		// it is behind, pull nextIndex back before probing; if its log is
		// divergent but the same length, the empty Append below still forces
		// a term check at prevIndex.
		if m.Index > n.log.lastIndex() {
			m.Index = n.log.lastIndex()
		}
		if m.Index+1 < p.nextIndex {
			p.nextIndex = m.Index + 1
		}
		if p.nextIndex < 1 {
			p.nextIndex = 1
		}
		if p.nextIndex <= n.log.lastIndex() || p.matchIndex < n.log.lastIndex() {
			n.sendAppend(m.From)
		}
	}
}

func (n *Node) handleSnapshotResp(m Message) {
	if n.state != StateLeader || m.Term != n.term {
		return
	}
	n.lastActive[m.From] = n.tick
	if m.Reject {
		return
	}
	if m.Index > n.log.lastIndex() {
		m.Index = n.log.lastIndex()
	}
	p, ok := n.progress[m.From]
	if !ok {
		p = &progress{nextIndex: n.log.lastIndex() + 1}
		n.progress[m.From] = p
	}
	if m.Index > p.matchIndex {
		p.matchIndex = m.Index
	}
	if m.Index+1 > p.nextIndex {
		p.nextIndex = m.Index + 1
	}
	n.maybeCommit()
	if n.state == StateLeader && p.nextIndex <= n.log.lastIndex() {
		n.sendAppend(m.From)
	}
}
