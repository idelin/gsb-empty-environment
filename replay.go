package gdoi

import "sort"

type replayState struct {
	initialized bool
	highest     uint32
	seen        map[uint32]struct{}
}

func (r *replayState) clone() replayState {
	cp := replayState{initialized: r.initialized, highest: r.highest}
	if len(r.seen) > 0 {
		cp.seen = make(map[uint32]struct{}, len(r.seen))
		for k := range r.seen {
			cp.seen[k] = struct{}{}
		}
	} else {
		cp.seen = make(map[uint32]struct{})
	}
	return cp
}

func (r *replayState) acceptPush(seq uint32, window uint32) error {
	if seq == 0 {
		return wrap(ErrSequence, "GROUPKEY-PUSH SEQ zero is reserved")
	}
	if r.seen == nil {
		r.seen = make(map[uint32]struct{})
	}
	if !r.initialized {
		r.initialized = true
		r.highest = seq
		r.seen[seq] = struct{}{}
		return nil
	}
	if seq > r.highest {
		delta := seq - r.highest
		if window == 0 || delta > window {
			r.seen = make(map[uint32]struct{})
		} else {
			lowest := seq - window
			for seen := range r.seen {
				if seen <= lowest {
					delete(r.seen, seen)
				}
			}
		}
		r.highest = seq
		r.seen[seq] = struct{}{}
		return nil
	}
	if window == 0 {
		return wrap(ErrReplay, "SEQ %d was already covered by highest %d", seq, r.highest)
	}
	lowest := r.highest - window
	if seq < lowest {
		return wrap(ErrReplay, "SEQ %d is outside replay window below %d", seq, lowest)
	}
	if _, ok := r.seen[seq]; ok {
		return wrap(ErrReplay, "SEQ %d has already been accepted", seq)
	}
	r.seen[seq] = struct{}{}
	return nil
}

func (r *replayState) acceptPull(seq uint32, window uint32) error {
	if !r.initialized {
		r.initialized = true
		r.highest = seq
		r.seen = map[uint32]struct{}{seq: {}}
		return nil
	}
	if seq < r.highest {
		return wrap(ErrSequence, "pull SEQ %d is below current cursor %d", seq, r.highest)
	}
	// A current cursor is authoritative. Treat the pull's value as the newest
	// value and clear stale reordering evidence.
	r.highest = seq
	r.seen = map[uint32]struct{}{seq: {}}
	_ = window
	return nil
}

// ReplayStatus is a copy of the anti-replay cursor for one group.
type ReplayStatus struct {
	GroupID     GroupID
	Initialized bool
	Highest     uint32
	Window      uint32
	Seen        []uint32
}

func replaySnapshot(group GroupID, r replayState, window uint32) ReplayStatus {
	status := ReplayStatus{
		GroupID:     GroupID{Type: group.Type, Data: append([]byte(nil), group.Data...)},
		Initialized: r.initialized,
		Highest:     r.highest,
		Window:      window,
	}
	for seq := range r.seen {
		status.Seen = append(status.Seen, seq)
	}
	sort.Slice(status.Seen, func(i, j int) bool { return status.Seen[i] < status.Seen[j] })
	return status
}
