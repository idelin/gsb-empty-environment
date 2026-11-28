package raft

import "encoding/binary"

// ReadIndex registers a linearizable read request. The returned ReadState is
// delivered through Ready only after (1) a quorum of the effective
// configuration has confirmed this leader is still current, and (2) the state
// machine has applied at least the commit index observed when the request
// arrived.
//
// On a follower the request is forwarded to the known leader.
func (n *Node) ReadIndex(ctx []byte) error {
	if n.stopped {
		return ErrStopped
	}
	if n.state == StateLeader {
		n.pendingReads = append(n.pendingReads, readRequest{
			index: n.commitIndex,
			ctx:   append([]byte(nil), ctx...),
			from:  None,
		})
		n.maybeStartReadRounds()
		return nil
	}
	if n.lead == None {
		return ErrNoLeader
	}
	n.send(Message{
		Type:    MsgReadIndex,
		From:    n.id,
		To:      n.lead,
		Term:    n.term,
		Context: append([]byte(nil), ctx...),
	})
	return nil
}

func (n *Node) handleReadIndexRequest(m Message) {
	if n.state != StateLeader {
		if n.lead != None && n.lead != m.From {
			n.send(Message{
				Type:    MsgReadIndex,
				From:    n.id,
				To:      n.lead,
				Term:    n.term,
				Context: append([]byte(nil), m.Context...),
			})
		}
		return
	}
	from := m.From
	if from == n.id {
		from = None
	}
	n.pendingReads = append(n.pendingReads, readRequest{
		index: n.commitIndex,
		ctx:   append([]byte(nil), m.Context...),
		from:  from,
	})
	n.maybeStartReadRounds()
}

func (n *Node) handleReadIndexResponse(m Message) {
	if n.state == StateLeader || m.From != n.lead {
		return
	}
	n.queueLocalRead(m.Index, m.Context)
}

func (n *Node) maybeStartReadRounds() {
	if n.state != StateLeader || !n.committedCurrentTerm() || len(n.pendingReads) == 0 {
		return
	}
	pending := n.pendingReads
	n.pendingReads = nil
	for _, req := range pending {
		n.startReadRound(req)
	}
}

func (n *Node) startReadRound(req readRequest) {
	cfg := n.effectiveConfig()
	n.readSeq++
	round := &readRound{
		id:      n.readSeq,
		index:   req.index,
		ctx:     append([]byte(nil), req.ctx...),
		from:    req.from,
		config:  cfg.Clone(),
		version: n.configVersion,
		granted: make(map[NodeID]bool),
	}
	if cfg.IsVoter(n.id) {
		round.granted[n.id] = true
	}
	n.readRounds[round.id] = round
	if round.config.Quorum(round.granted) {
		n.completeReadRound(round)
		return
	}
	n.sendReadHeartbeats(round)
}

func (n *Node) sendReadHeartbeats(round *readRound) {
	ctx := encodeReadID(round.id)
	for _, id := range round.config.VoterUnion() {
		if id == n.id {
			continue
		}
		n.send(Message{
			Type:    MsgHeartbeat,
			From:    n.id,
			To:      id,
			Term:    n.term,
			Commit:  n.commitIndex,
			Context: ctx,
		})
	}
}

func (n *Node) confirmReadHeartbeat(from NodeID, ctx []byte) {
	id, ok := decodeReadID(ctx)
	if !ok {
		return
	}
	round, ok := n.readRounds[id]
	if !ok {
		return
	}
	if round.version != n.configVersion {
		n.refreshReadRound(round)
	}
	if round.config.IsVoter(from) {
		round.granted[from] = true
	}
	if round.config.Quorum(round.granted) {
		n.completeReadRound(round)
	}
}

func (n *Node) refreshReadRound(round *readRound) {
	cfg := n.effectiveConfig()
	round.config = cfg.Clone()
	round.version = n.configVersion
	round.granted = make(map[NodeID]bool)
	if cfg.IsVoter(n.id) {
		round.granted[n.id] = true
	}
	if !round.config.Quorum(round.granted) {
		n.sendReadHeartbeats(round)
	}
}

func (n *Node) completeReadRound(round *readRound) {
	if _, ok := n.readRounds[round.id]; !ok {
		return
	}
	delete(n.readRounds, round.id)
	if round.from == None || round.from == n.id {
		n.queueLocalRead(round.index, round.ctx)
		return
	}
	n.send(Message{
		Type:    MsgReadIndexResp,
		From:    n.id,
		To:      round.from,
		Term:    n.term,
		Index:   round.index,
		Context: append([]byte(nil), round.ctx...),
	})
}

func encodeReadID(id uint64) []byte {
	b := make([]byte, 8)
	binary.BigEndian.PutUint64(b, id)
	return b
}

func decodeReadID(b []byte) (uint64, bool) {
	if len(b) != 8 {
		return 0, false
	}
	return binary.BigEndian.Uint64(b), true
}
