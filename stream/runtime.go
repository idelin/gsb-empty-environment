package stream

import (
	"fmt"
	"sort"
)

// completeCheckpoint captures the atomic snapshot, persists it, broadcasts
// the aligned barrier and drains blocked channels in global arrival order.
// Caller holds op.mu.
func (op *Operator) completeCheckpoint() {
	align := op.align
	for _, name := range op.order {
		ch := op.channels[name]
		if len(ch.buffer) > 0 {
			align.buffers[name] = append([]Element(nil), ch.buffer...)
		}
	}
	snap := op.captureSnapshot(align)
	op.persist(snap)
	if op.cfg.Mode == AlignedMode {
		op.output.EmitBarrier(align.barrierID)
	}
	op.align = nil
	op.drain(align)
}

// drain re-injects buffered elements in global ingress sequence and
// unblocks every channel. Caller holds op.mu.
func (op *Operator) drain(align *alignment) {
	type queued struct {
		channel string
		elem    Element
	}
	var all []queued
	for name, elems := range align.buffers {
		for _, elem := range elems {
			all = append(all, queued{channel: name, elem: elem})
		}
	}
	sort.SliceStable(all, func(i, j int) bool { return all[i].elem.Seq < all[j].elem.Seq })
	for _, item := range all {
		ch := op.channels[item.channel]
		switch item.elem.Kind {
		case KindRecord:
			ch.committedOffset++
			op.processRecord(item.elem.Record)
		case KindWatermark:
			op.applyWatermark(ch, item.elem.Watermark)
		}
	}
	for _, name := range op.order {
		ch := op.channels[name]
		ch.blocked = false
		ch.arrived = false
		ch.buffer = nil
	}
}

// applyWatermark updates a channel watermark and recomputes the global
// minimum over non-idle channels, then advances event-time windows.
// Caller holds op.mu.
func (op *Operator) applyWatermark(ch *inputChannel, ts int64) {
	ch.watermark = ts
	ch.committedOffset++
	op.recomputeWatermark()
}

// recomputeWatermark takes the min watermark across all non-idle channels.
// When every channel is idle the global watermark holds its previous value.
// Caller holds op.mu.
func (op *Operator) recomputeWatermark() {
	candidate := MinWatermark
	active := false
	for _, name := range op.order {
		ch := op.channels[name]
		if ch.idle {
			continue
		}
		if !active {
			candidate = ch.watermark
			active = true
			continue
		}
		if ch.watermark < candidate {
			candidate = ch.watermark
		}
	}
	if !active {
		return
	}
	// Reactivating an idle channel can legitimately lower the minimum;
	// ordinary watermark progress only moves it forward because channel
	// watermarks are monotonic.
	if candidate == op.globalWM {
		return
	}
	op.globalWM = candidate
	op.advanceWindows(candidate)
	op.output.EmitWatermark(candidate)
}

// CheckIdle marks channels whose last activity exceeds IdleTimeout. It is
// driven by the configured Clock so replay tests stay deterministic.
func (op *Operator) CheckIdle() {
	op.mu.Lock()
	defer op.mu.Unlock()
	if op.cfg.IdleTimeout <= 0 {
		return
	}
	now := op.clock.Now()
	changed := false
	for _, name := range op.order {
		ch := op.channels[name]
		if ch.idle || ch.blocked {
			continue
		}
		if now.Sub(ch.lastActivity) >= op.cfg.IdleTimeout {
			ch.idle = true
			op.output.EmitIdle(name, true)
			changed = true
		}
	}
	if changed {
		op.recomputeWatermark()
	}
}

// captureSnapshot serializes the full operator state at barrier alignment.
// Caller holds op.mu.
func (op *Operator) captureSnapshot(align *alignment) *Snapshot {
	snap := &Snapshot{
		CheckpointID:    align.barrierID,
		Mode:            op.cfg.Mode,
		GlobalWatermark: op.globalWM,
		State:           op.state.Snapshot(),
		CreatedAt:       op.clock.Now(),
	}
	for _, name := range op.order {
		ch := op.channels[name]
		cs := ChannelSnapshot{
			Name:            name,
			Watermark:       ch.watermark,
			Idle:            ch.idle,
			DeliveredOffset: ch.deliveredOffset,
			LastActivity:    ch.lastActivity,
			Blocked:         ch.blocked,
			Arrived:         ch.arrived,
		}
		if len(ch.buffer) > 0 {
			cs.Buffer = append([]Element(nil), ch.buffer...)
		}
		if op.cfg.Mode == UnalignedMode {
			// Overflow records are part of unaligned state and are
			// restored without source replay.
			cs.CommittedOffset = ch.deliveredOffset
		} else {
			// Aligned state only covers records processed before the
			// barrier; buffered records are replayed by the source.
			cs.CommittedOffset = ch.committedOffset
		}
		snap.Channels = append(snap.Channels, cs)
	}
	if op.cfg.Mode == UnalignedMode {
		snap.Pending = &PendingSnapshot{
			BarrierID: align.barrierID,
			Arrived:   cloneArrived(align.arrived),
			Buffers:   cloneBuffers(align.buffers),
		}
	}
	return snap
}

func cloneArrived(in map[string]bool) map[string]bool {
	out := make(map[string]bool, len(in))
	for k, v := range in {
		out[k] = v
	}
	return out
}

func cloneBuffers(in map[string][]Element) map[string][]Element {
	out := make(map[string][]Element, len(in))
	for k, v := range in {
		if len(v) > 0 {
			out[k] = append([]Element(nil), v...)
		}
	}
	return out
}

// persist saves the snapshot either synchronously or on a background
// goroutine. The in-memory snapshot is already captured before this call,
// so the background writer never observes mutating operator state.
func (op *Operator) persist(snap *Snapshot) {
	if op.store == nil {
		return
	}
	op.pendingWG.Add(1)
	op.pendingMu.Lock()
	op.pendingID = snap.CheckpointID
	op.saveErr = nil
	op.pendingMu.Unlock()
	save := func() error {
		defer op.pendingWG.Done()
		if err := op.store.Save(snap); err != nil {
			op.pendingMu.Lock()
			op.saveErr = err
			op.pendingMu.Unlock()
			return err
		}
		return nil
	}
	if op.cfg.AsyncCheckpoint {
		go func() { _ = save() }()
		return
	}
	_ = save()
}

// WaitPending blocks until every asynchronous checkpoint write has settled
// and returns the first persistence error encountered.
func (op *Operator) WaitPending() error {
	op.pendingWG.Wait()
	op.pendingMu.Lock()
	defer op.pendingMu.Unlock()
	return op.saveErr
}

// PendingCheckpoint reports the id of the most recently triggered
// checkpoint whose write may still be in flight.
func (op *Operator) PendingCheckpoint() (int64, bool) {
	op.pendingMu.Lock()
	defer op.pendingMu.Unlock()
	if op.pendingID == 0 {
		return 0, false
	}
	return op.pendingID, op.saveErr == nil
}

// Restore resets the operator to exactly the state captured by snap and
// returns the snapshot for driver-side offset bookkeeping. After an
// unaligned restore the in-flight overflow buffers are replayed in global
// arrival order, so subsequent source delivery continues without
// duplicates.
func (op *Operator) Restore(snap *Snapshot) error {
	if err := op.WaitPending(); err != nil {
		return err
	}
	op.mu.Lock()
	defer op.mu.Unlock()
	op.state.Restore(snap.State)
	op.globalWM = snap.GlobalWatermark
	op.align = nil
	op.seq = 0
	for _, cs := range snap.Channels {
		ch, ok := op.channels[cs.Name]
		if !ok {
			return fmt.Errorf("%w: snapshot channel %q", ErrUnknownChannel, cs.Name)
		}
		ch.watermark = cs.Watermark
		ch.idle = cs.Idle
		ch.lastActivity = cs.LastActivity
		ch.deliveredOffset = cs.DeliveredOffset
		ch.committedOffset = cs.CommittedOffset
		ch.blocked = false
		ch.arrived = false
		ch.buffer = nil
	}
	if snap.Mode == UnalignedMode && snap.Pending != nil {
		op.replayPending(snap.Pending)
	}
	return nil
}

// replayPending re-injects unaligned overflow buffers and finishes the
// in-flight checkpoint as if alignment had just completed. Caller holds
// op.mu.
func (op *Operator) replayPending(pending *PendingSnapshot) {
	align := &alignment{
		barrierID: pending.BarrierID,
		arrived:   cloneArrived(pending.Arrived),
		buffers:   cloneBuffers(pending.Buffers),
	}
	if len(align.arrived) == len(op.order) {
		op.drain(align)
	}
}
