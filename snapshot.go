package raft

// CreateSnapshot compacts the log through index. The snapshot captures the
// configuration effective at that index, so subsequent InstallSnapshot calls
// preserve joint-consensus state even when C_old,new is the latest entry.
func (n *Node) CreateSnapshot(index uint64, data []byte) error {
	if n.stopped {
		return ErrStopped
	}
	if index == 0 || index < n.log.snapshot.Index {
		return ErrSnapshotOutOfDate
	}
	if index > n.commitIndex {
		return ErrUnavailable
	}
	conf := n.configAt(index)
	n.log.compactTo(index, data, conf)
	n.configVersion++
	if n.appliedIndex < index {
		n.appliedIndex = index
	}
	if n.persisted < index {
		n.persisted = index
	}
	if n.state == StateLeader {
		ids := n.effectiveConfig().ReplicationSet()
		for _, id := range ids {
			p := n.progress[id]
			if id != n.id && p != nil && p.nextIndex <= index {
				n.sendSnapshot(id)
			}
		}
	}
	return nil
}

// Restore replaces the local log with a snapshot. It is primarily useful for
// restarting a node from durable state.
func (n *Node) Restore(s Snapshot) error {
	if n.stopped {
		return ErrStopped
	}
	if s.Index <= n.log.snapshot.Index || s.Index < n.commitIndex {
		return ErrSnapshotOutOfDate
	}
	s.Conf = s.Conf.normalized()
	n.log.restore(s)
	if s.Term > n.term {
		n.term = s.Term
		n.vote = None
	}
	n.configVersion++
	n.commitIndex = s.Index
	n.persisted = s.Index
	n.appliedIndex = s.Index
	n.noopIndex = 0
	return nil
}

// InstallSnapshot is an alias for Restore.
func (n *Node) InstallSnapshot(s Snapshot) error { return n.Restore(s) }

func (n *Node) handleSnapshot(m Message) {
	if m.Snapshot == nil {
		return
	}
	if m.Term < n.term {
		n.send(Message{
			Type:   MsgSnapResp,
			From:   n.id,
			To:     m.From,
			Term:   n.term,
			Index:  n.commitIndex,
			Reject: true,
		})
		return
	}
	if n.state != StateFollower {
		n.becomeFollower(m.Term, m.From)
	}
	n.lead = m.From
	n.lastLeaderContact = n.tick
	n.electionElapsed = 0

	snap := m.Snapshot.Clone()
	snap.Conf = snap.Conf.normalized()
	if snap.Index <= n.commitIndex {
		n.send(Message{
			Type:  MsgSnapResp,
			From:  n.id,
			To:    m.From,
			Term:  n.term,
			Index: n.commitIndex,
		})
		return
	}
	if snap.Index <= n.log.snapshot.Index {
		n.send(Message{
			Type:  MsgSnapResp,
			From:  n.id,
			To:    m.From,
			Term:  n.term,
			Index: n.log.snapshot.Index,
		})
		return
	}
	n.log.restore(snap)
	n.configVersion++
	n.commitIndex = snap.Index
	n.pendingSnapshot = &snap
	n.noopIndex = 0
	n.send(Message{
		Type:  MsgSnapResp,
		From:  n.id,
		To:    m.From,
		Term:  n.term,
		Index: snap.Index,
	})
}
