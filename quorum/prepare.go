package quorum

import (
	"fmt"
	"sort"
)

// prepareFlow is the leader-switch procedure. The candidate first makes a
// durable promise for newEpoch on a majority via Prepare and collects every
// block version the majority knows (committed and pending). It then merges
// the highest (epoch, seq) record per block and forces those records to a
// majority via Append before the node becomes Ready and accepts new writes.
type prepareFlow struct {
	epoch   uint64
	merged  map[BlockID]Record
	acks    map[NodeID]struct{}
	settled map[NodeID]struct{}
	rpcIDs  []uint64
	done    bool

	recoveryRecords []Record
	recAcks         map[BlockID]map[NodeID]struct{}
	recSettled      map[BlockID]map[NodeID]struct{}
	recRPCs         []uint64
}

// StartPrepare begins a leader switch to epoch. It is invoked by the
// simulator (or an external controller) on the new candidate.
func (n *Node) StartPrepare(epoch uint64) {
	if n.prepare != nil && !n.prepare.done {
		n.host.PrepareComplete(epoch, fmt.Errorf("quorum: prepare already running for epoch %d", n.prepare.epoch))
		return
	}
	if epoch < n.store.PromiseEpoch() {
		n.host.PrepareComplete(epoch, &FenceError{
			Node: n.id, RequestEpoch: epoch, LatestEpoch: n.store.PromiseEpoch(),
		})
		return
	}

	n.role = RoleCandidate
	n.epoch = epoch
	n.ready = false
	if err := n.store.SetPromiseEpoch(epoch); err != nil {
		n.host.PrepareComplete(epoch, err)
		return
	}

	f := &prepareFlow{
		epoch:      epoch,
		merged:     make(map[BlockID]Record),
		acks:       make(map[NodeID]struct{}),
		settled:    make(map[NodeID]struct{}),
		recAcks:    make(map[BlockID]map[NodeID]struct{}),
		recSettled: make(map[BlockID]map[NodeID]struct{}),
	}
	n.prepare = f

	for _, rec := range n.store.All() {
		f.merged[rec.Block] = rec.Copy()
	}
	n.emit("prepare-start", epoch, fmt.Sprintf("node %s begins Prepare(new_epoch=%d)", n.id, epoch))

	for _, peer := range n.peers() {
		peer := peer
		req := &Request{Kind: KindPrepare, Epoch: epoch, To: peer}
		rpcID := n.sendRPC(req, n.cfg.RPCTimeout, func(resp *Response) {
			n.onPrepareAck(f, peer, resp)
		})
		f.rpcIDs = append(f.rpcIDs, rpcID)
	}
	n.checkPrepareQuorum(f)
}

func (n *Node) onPrepareAck(f *prepareFlow, target NodeID, resp *Response) {
	if f.done {
		return
	}
	if resp == nil {
		return
	}
	f.settled[target] = struct{}{}

	if resp.RejectedByEpoch {
		f.done = true
		n.cancelRPCs(f.rpcIDs)
		n.prepare = nil
		latest := resp.LatestEpoch
		n.adoptHigherEpoch(latest)
		n.emit("prepare-fenced", f.epoch,
			fmt.Sprintf("Prepare(%d) rejected by %s, latest=%d", f.epoch, target, latest))
		n.host.PrepareComplete(f.epoch, &FenceError{
			Node: target, RequestEpoch: f.epoch, LatestEpoch: latest,
		})
		return
	}
	if !resp.OK {
		n.emit("prepare-ack-error", f.epoch, fmt.Sprintf("from=%s err=%s", target, resp.Err))
		n.checkPrepareSettled(f)
		return
	}

	f.acks[target] = struct{}{}
	for _, rec := range resp.Records {
		incoming := rec.Copy()
		existing, ok := f.merged[incoming.Block]
		if !ok || incoming.Ver().Greater(existing.Ver()) {
			f.merged[incoming.Block] = incoming
		}
	}
	n.emit("prepare-ack", f.epoch,
		fmt.Sprintf("from=%s promised=%d records=%d", target, resp.PromiseEpoch, len(resp.Records)))
	n.checkPrepareQuorum(f)
}

// preparePeerThreshold is the number of peer acks needed; the candidate
// itself counts as one quorum voter.
func (n *Node) preparePeerThreshold() int { return n.cfg.Quorum - 1 }

func (n *Node) checkPrepareQuorum(f *prepareFlow) {
	if f.done {
		return
	}
	if len(f.acks) >= n.preparePeerThreshold() {
		n.startRecovery(f)
		return
	}
	n.checkPrepareSettled(f)
}

func (n *Node) checkPrepareSettled(f *prepareFlow) {
	if f.done || len(f.settled) < len(n.peers()) {
		return
	}
	if len(f.acks) >= n.preparePeerThreshold() {
		n.startRecovery(f)
		return
	}
	f.done = true
	n.cancelRPCs(f.rpcIDs)
	n.prepare = nil
	n.role = RoleFollower
	n.host.PrepareComplete(f.epoch, fmt.Errorf("%w: Prepare(%d) gathered %d/%d peer acks",
		ErrQuorumTimeout, f.epoch, len(f.acks), n.preparePeerThreshold()))
}

// startRecovery reconciles every merged block to a majority using the
// highest (epoch, seq) record collected from the Prepare quorum.
func (n *Node) startRecovery(f *prepareFlow) {
	n.cancelRPCs(f.rpcIDs)

	blocks := make([]BlockID, 0, len(f.merged))
	for block := range f.merged {
		blocks = append(blocks, block)
	}
	sort.Slice(blocks, func(i, j int) bool { return blocks[i] < blocks[j] })

	f.recoveryRecords = make([]Record, 0, len(blocks))
	for _, block := range blocks {
		rec := f.merged[block].Copy()
		f.recoveryRecords = append(f.recoveryRecords, rec)
		n.applyIfNewer(rec)
		if rec.Seq > n.seqClock {
			n.seqClock = rec.Seq
		}
	}

	n.emit("recovery-start", f.epoch,
		fmt.Sprintf("Prepare quorum reached with %d peer acks; reconciling %d blocks", len(f.acks), len(f.recoveryRecords)))

	for _, rec := range f.recoveryRecords {
		block := rec.Block
		f.recAcks[block] = map[NodeID]struct{}{n.id: {}}
		f.recSettled[block] = make(map[NodeID]struct{})
		for _, peer := range n.peers() {
			peer := peer
			payload := rec.Copy()
			req := &Request{Kind: KindAppend, Epoch: f.epoch, To: peer, Record: &payload}
			rpcID := n.sendRPC(req, n.cfg.RPCTimeout, func(resp *Response) {
				n.onRecoveryAppend(f, block, peer, resp)
			})
			f.recRPCs = append(f.recRPCs, rpcID)
		}
	}
	n.checkRecoveryQuorum(f)
}

func (n *Node) onRecoveryAppend(f *prepareFlow, block BlockID, target NodeID, resp *Response) {
	if f.done {
		return
	}
	if resp == nil {
		return
	}
	if f.recSettled[block] == nil {
		f.recSettled[block] = make(map[NodeID]struct{})
	}
	f.recSettled[block][target] = struct{}{}

	if resp.RejectedByEpoch {
		f.done = true
		n.cancelRPCs(f.recRPCs)
		n.prepare = nil
		latest := resp.LatestEpoch
		n.adoptHigherEpoch(latest)
		n.emit("recovery-fenced", f.epoch,
			fmt.Sprintf("recovery append block=%s to %s rejected, latest=%d", block, target, latest))
		n.host.PrepareComplete(f.epoch, &FenceError{
			Node: target, RequestEpoch: f.epoch, LatestEpoch: latest,
		})
		return
	}
	if resp.OK {
		if f.recAcks[block] == nil {
			f.recAcks[block] = make(map[NodeID]struct{})
		}
		f.recAcks[block][target] = struct{}{}
	}
	n.checkRecoveryQuorum(f)
}

func (n *Node) checkRecoveryQuorum(f *prepareFlow) {
	if f.done {
		return
	}
	allQuorum := true
	for _, rec := range f.recoveryRecords {
		acks := f.recAcks[rec.Block]
		if len(acks) < n.cfg.Quorum {
			allQuorum = false
			settled := f.recSettled[rec.Block]
			if len(settled) >= len(n.peers()) {
				f.done = true
				n.cancelRPCs(f.recRPCs)
				n.prepare = nil
				n.role = RoleFollower
				n.host.PrepareComplete(f.epoch, fmt.Errorf(
					"%w: recovery of block %s reached %d/%d", ErrQuorumTimeout, rec.Block, len(acks), n.cfg.Quorum))
				return
			}
		}
	}
	if !allQuorum {
		return
	}

	f.done = true
	n.cancelRPCs(f.recRPCs)
	n.prepare = nil
	n.role = RoleLeader
	n.ready = true
	n.epoch = f.epoch
	n.leaseUntil = n.host.HostNow() + n.cfg.LeaseTTL
	n.emit("prepare-complete", f.epoch,
		fmt.Sprintf("epoch %d leader ready; recovered %d blocks to quorum", f.epoch, len(f.recoveryRecords)))
	n.host.PrepareComplete(f.epoch, nil)
}
