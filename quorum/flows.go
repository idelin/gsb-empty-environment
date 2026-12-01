package quorum

import (
	"bytes"
	"fmt"
)

// writeFlow tracks one client write from proposal to quorum commit.
type writeFlow struct {
	opID   uint64
	rec    Record
	acks   map[NodeID]struct{}
	rpcIDs []uint64
	done   bool
}

// StartClientWrite proposes a block write on the leader. The leader applies
// the record to its durable store first (it is one quorum voter), assigns
// the next (epoch, seq) version from its logical clock, then replicates via
// Append and commits once Quorum replicas acknowledge.
func (n *Node) StartClientWrite(opID uint64, block BlockID, data []byte) {
	complete := func(res OpResult) { n.host.ClientOpComplete(opID, res) }
	if n.role != RoleLeader {
		complete(OpResult{OpID: opID, Ok: false,
			Err: fmt.Errorf("%w: node %s is %s", ErrNotLeader, n.id, n.role)})
		return
	}
	if !n.ready {
		complete(OpResult{OpID: opID, Ok: false,
			Err: fmt.Errorf("%w: node %s epoch %d", ErrNotReady, n.id, n.epoch)})
		return
	}
	now := n.host.HostNow()
	if now > n.leaseUntil {
		n.emit("lease-expired", n.epoch, fmt.Sprintf("now=%d leaseUntil=%d", now, n.leaseUntil))
		n.role = RoleFollower
		n.ready = false
		complete(OpResult{OpID: opID, Ok: false,
			Err: fmt.Errorf("%w: now=%d until=%d", ErrLeaseExpired, now, n.leaseUntil)})
		return
	}

	n.seqClock++
	ver := Version{Epoch: n.epoch, Seq: n.seqClock}
	rec := NewRecord(block, ver, data)
	if err := n.store.Put(rec); err != nil {
		complete(OpResult{OpID: opID, Ok: false, Err: err})
		return
	}

	f := &writeFlow{
		opID: opID,
		rec:  rec,
		acks: map[NodeID]struct{}{n.id: {}},
	}
	n.writes[opID] = f
	n.emit("write-start", n.epoch,
		fmt.Sprintf("op=%d block=%s ver=%s bytes=%d", opID, block, ver, len(data)))

	for _, peer := range n.peers() {
		peer := peer
		payload := rec
		req := &Request{Kind: KindAppend, Epoch: n.epoch, To: peer, Record: &payload}
		rpcID := n.sendRPC(req, n.cfg.RPCTimeout, func(resp *Response) {
			n.onWriteAppend(f, peer, resp)
		})
		f.rpcIDs = append(f.rpcIDs, rpcID)
	}
	n.checkWriteQuorum(f)
}

func (n *Node) onWriteAppend(f *writeFlow, target NodeID, resp *Response) {
	if f.done {
		return
	}
	if resp == nil {
		// Retry cap exhausted; default config retries forever.
		return
	}
	if resp.RejectedByEpoch {
		f.done = true
		n.cancelRPCs(f.rpcIDs)
		delete(n.writes, f.opID)
		fence := &FenceError{Node: resp.From, RequestEpoch: n.epoch, LatestEpoch: resp.LatestEpoch}
		n.emit("write-fenced", n.epoch, fence.Error())
		n.adoptHigherEpoch(resp.LatestEpoch)
		n.host.ClientOpComplete(f.opID, OpResult{OpID: f.opID, Ok: false, Err: fence})
		return
	}
	if !resp.OK {
		f.done = true
		n.cancelRPCs(f.rpcIDs)
		delete(n.writes, f.opID)
		n.host.ClientOpComplete(f.opID, OpResult{
			OpID: f.opID, Ok: false,
			Err: fmt.Errorf("append to %s failed: %s", target, resp.Err),
		})
		return
	}
	f.acks[target] = struct{}{}
	n.checkWriteQuorum(f)
}

func (n *Node) checkWriteQuorum(f *writeFlow) {
	if f.done || len(f.acks) < n.cfg.Quorum {
		return
	}
	f.done = true
	n.cancelRPCs(f.rpcIDs)
	delete(n.writes, f.opID)
	n.emit("write-commit", f.rec.Epoch,
		fmt.Sprintf("op=%d block=%s ver=%s acks=%d/%d",
			f.opID, f.rec.Block, f.rec.Ver(), len(f.acks), n.cfg.Quorum))
	n.host.ClientOpComplete(f.opID, OpResult{
		OpID:    f.opID,
		Ok:      true,
		Version: f.rec.Ver(),
		Data:    append([]byte(nil), f.rec.Data...),
	})
}

// readFlow tracks a quorum read and, when replicas disagree, the repair
// phase that propagates the highest version back to laggards.
type readFlow struct {
	opID     uint64
	block    BlockID
	replies  map[NodeID]*Record
	settled  map[NodeID]struct{}
	rejected map[NodeID]uint64
	rpcIDs   []uint64

	done          bool
	repairing     bool
	winner        Record
	hasWinner     bool
	repairAcks    map[NodeID]struct{}
	repairSettled map[NodeID]struct{}
	repairRPCs    []uint64
}

// StartClientRead runs a strong quorum read coordinated by the leader.
// It gathers local plus replica versions, chooses the highest (epoch, seq),
// and if the majority returns different versions writes the winner back to
// lagging replicas and waits for a repair quorum before returning. A stale
// value is never returned when versions disagree.
func (n *Node) StartClientRead(opID uint64, block BlockID) {
	complete := func(res OpResult) { n.host.ClientOpComplete(opID, res) }
	if n.role != RoleLeader {
		complete(OpResult{OpID: opID, Ok: false,
			Err: fmt.Errorf("%w: node %s is %s", ErrNotLeader, n.id, n.role)})
		return
	}
	if !n.ready {
		complete(OpResult{OpID: opID, Ok: false,
			Err: fmt.Errorf("%w: node %s epoch %d", ErrNotReady, n.id, n.epoch)})
		return
	}
	now := n.host.HostNow()
	if now > n.leaseUntil {
		n.role = RoleFollower
		n.ready = false
		complete(OpResult{OpID: opID, Ok: false,
			Err: fmt.Errorf("%w: now=%d until=%d", ErrLeaseExpired, now, n.leaseUntil)})
		return
	}

	f := &readFlow{
		opID:          opID,
		block:         block,
		replies:       make(map[NodeID]*Record),
		settled:       make(map[NodeID]struct{}),
		rejected:      make(map[NodeID]uint64),
		repairAcks:    make(map[NodeID]struct{}),
		repairSettled: make(map[NodeID]struct{}),
	}
	n.reads[opID] = f
	if rec, ok := n.store.Get(block); ok {
		copyRec := rec.Copy()
		f.replies[n.id] = &copyRec
	} else {
		f.replies[n.id] = nil
	}
	n.emit("read-start", n.epoch, fmt.Sprintf("op=%d block=%s", opID, block))

	for _, peer := range n.peers() {
		peer := peer
		req := &Request{Kind: KindRead, Epoch: n.epoch, To: peer, Block: block}
		rpcID := n.sendRPC(req, n.cfg.RPCTimeout, func(resp *Response) {
			n.onReadReply(f, peer, resp)
		})
		f.rpcIDs = append(f.rpcIDs, rpcID)
	}
	n.resolveRead(f)
}

func (n *Node) onReadReply(f *readFlow, target NodeID, resp *Response) {
	if f.done || f.repairing {
		return
	}
	if resp == nil {
		return
	}
	f.settled[target] = struct{}{}
	if resp.RejectedByEpoch {
		f.rejected[target] = resp.LatestEpoch
		n.emit("read-fence", n.epoch, fmt.Sprintf("read %s fenced by %s latest=%d", f.block, target, resp.LatestEpoch))
		n.adoptHigherEpoch(resp.LatestEpoch)
		n.resolveRead(f)
		return
	}
	if !resp.OK {
		n.emit("read-reply-error", n.epoch, fmt.Sprintf("from=%s err=%s", target, resp.Err))
		n.resolveRead(f)
		return
	}
	if resp.Record != nil {
		copyRec := resp.Record.Copy()
		f.replies[target] = &copyRec
	} else {
		f.replies[target] = nil
	}
	n.resolveRead(f)
}

func (n *Node) resolveRead(f *readFlow) {
	if f.done || f.repairing {
		return
	}
	if len(f.replies) < n.cfg.Quorum {
		if len(f.settled) >= len(n.peers()) {
			n.failRead(f, fmt.Errorf("%w: only %d/%d read replies for block %s",
				ErrQuorumTimeout, len(f.replies), n.cfg.Quorum, f.block))
		}
		return
	}

	winner, hasWinner := maxRecordVersion(f.replies)
	f.winner = winner
	f.hasWinner = hasWinner

	agreed := true
	if !hasWinner {
		for _, rec := range f.replies {
			if rec != nil {
				agreed = false
				break
			}
		}
	} else {
		for _, rec := range f.replies {
			if rec == nil || !rec.Ver().Equal(winner.Ver()) || !bytes.Equal(rec.Data, winner.Data) {
				agreed = false
				break
			}
		}
	}

	if agreed {
		f.done = true
		n.cancelRPCs(f.rpcIDs)
		delete(n.reads, f.opID)
		if hasWinner {
			n.emit("read-ok", winner.Epoch,
				fmt.Sprintf("op=%d block=%s ver=%s repair=false", f.opID, f.block, winner.Ver()))
			n.host.ClientOpComplete(f.opID, OpResult{
				OpID: f.opID, Ok: true, Version: winner.Ver(),
				Data: append([]byte(nil), winner.Data...),
			})
		} else {
			n.emit("read-empty", 0, fmt.Sprintf("op=%d block=%s has no record", f.opID, f.block))
			n.host.ClientOpComplete(f.opID, OpResult{OpID: f.opID, Ok: true})
		}
		return
	}

	n.startReadRepair(f, winner, hasWinner)
}

func (n *Node) failRead(f *readFlow, cause error) {
	f.done = true
	n.cancelRPCs(f.rpcIDs)
	delete(n.reads, f.opID)
	if fence, ok := maxFence(f.rejected); ok {
		n.host.ClientOpComplete(f.opID, OpResult{OpID: f.opID, Ok: false, Err: fence})
		return
	}
	n.host.ClientOpComplete(f.opID, OpResult{OpID: f.opID, Ok: false, Err: cause})
}

func maxFence(rejected map[NodeID]uint64) (*FenceError, bool) {
	var latest uint64
	var node NodeID
	for id, epoch := range rejected {
		if epoch > latest {
			latest = epoch
			node = id
		}
	}
	if latest == 0 {
		return nil, false
	}
	return &FenceError{Node: node, LatestEpoch: latest}, true
}

// startReadRepair propagates the highest observed version to every replica
// and waits for a repair quorum before the read is allowed to return.
func (n *Node) startReadRepair(f *readFlow, winner Record, hasWinner bool) {
	f.repairing = true
	n.cancelRPCs(f.rpcIDs)

	if hasWinner {
		if local, ok := n.store.Get(f.block); !ok || local.Ver().Less(winner.Ver()) {
			n.applyIfNewer(winner)
		}
		f.repairAcks[n.id] = struct{}{}
	} else {
		f.repairAcks[n.id] = struct{}{}
	}

	n.emit("read-repair-start", winner.Epoch,
		fmt.Sprintf("op=%d block=%s winner=%s replies=%d", f.opID, f.block, winner.Ver(), len(f.replies)))

	for _, peer := range n.peers() {
		peer := peer
		payload := winner.Copy()
		req := &Request{Kind: KindAppend, Epoch: n.epoch, To: peer, Record: &payload}
		rpcID := n.sendRPC(req, n.cfg.RPCTimeout, func(resp *Response) {
			n.onRepairAppend(f, peer, resp)
		})
		f.repairRPCs = append(f.repairRPCs, rpcID)
	}
	n.checkRepairQuorum(f)
}

func (n *Node) onRepairAppend(f *readFlow, target NodeID, resp *Response) {
	if f.done {
		return
	}
	if resp == nil {
		return
	}
	f.repairSettled[target] = struct{}{}
	if resp.RejectedByEpoch {
		n.adoptHigherEpoch(resp.LatestEpoch)
		n.emit("read-repair-fence", n.epoch,
			fmt.Sprintf("repair %s -> %s fenced latest=%d", f.block, target, resp.LatestEpoch))
		n.checkRepairQuorum(f)
		return
	}
	if resp.OK {
		f.repairAcks[target] = struct{}{}
	}
	n.checkRepairQuorum(f)
}

func (n *Node) checkRepairQuorum(f *readFlow) {
	if f.done {
		return
	}
	if len(f.repairAcks) >= n.cfg.Quorum {
		f.done = true
		n.cancelRPCs(f.repairRPCs)
		delete(n.reads, f.opID)
		winner := f.winner
		n.emit("read-repair-done", winner.Epoch,
			fmt.Sprintf("op=%d block=%s ver=%s repair=true acks=%d",
				f.opID, f.block, winner.Ver(), len(f.repairAcks)))
		n.host.ClientOpComplete(f.opID, OpResult{
			OpID:     f.opID,
			Ok:       true,
			Version:  winner.Ver(),
			Data:     append([]byte(nil), winner.Data...),
			Repaired: true,
		})
		return
	}
	if len(f.repairSettled) >= len(n.peers()) {
		f.done = true
		n.cancelRPCs(f.repairRPCs)
		delete(n.reads, f.opID)
		n.host.ClientOpComplete(f.opID, OpResult{
			OpID: f.opID, Ok: false,
			Err: fmt.Errorf("%w: read repair for block %s reached only %d/%d replicas",
				ErrQuorumTimeout, f.block, len(f.repairAcks), n.cfg.Quorum),
		})
	}
}
