package h2state

import "strconv"

// Priority is the RFC 9218 incremental prioritization state of one node.
type Priority struct {
	// Urgency is in the range 0..7; lower values are more urgent.
	Urgency uint8
	// Incremental marks incremental (progressive) responses. Non-incremental
	// nodes at the same urgency are served before incremental nodes.
	Incremental bool
}

type schedNode struct {
	id    uint32
	prio  Priority
	ready bool
}

type urgencyLevel struct {
	// fifo holds ready non-incremental streams in enqueue order.
	fifo []uint32
	// rr holds ready incremental streams; cursor points at the next RR slot.
	rr     []uint32
	cursor int
}

// Scheduler implements the RFC 9218 §4.2/4.3 scheduling algorithm over a flat
// set of stream nodes under a single root parent. Lower urgency levels preempt
// higher ones; within a level non-incremental nodes run first (FIFO), followed
// by incremental nodes in round-robin order.
type Scheduler struct {
	nodes  map[uint32]*schedNode
	levels [8]urgencyLevel
}

func NewScheduler() *Scheduler {
	return &Scheduler{nodes: make(map[uint32]*schedNode)}
}

// Add registers a stream. Adding an existing id replaces its registration.
func (s *Scheduler) Add(id uint32, p Priority, ready bool) error {
	if p.Urgency > 7 {
		return &ConnectionError{Code: ErrCodeProtocol, Reason: "priority urgency out of range"}
	}
	if old, ok := s.nodes[id]; ok {
		s.detach(id, old.prio)
	}
	s.nodes[id] = &schedNode{id: id, prio: p, ready: ready}
	if ready {
		s.attach(id, p)
	}
	return nil
}

// Remove deletes a stream from every scheduling structure.
func (s *Scheduler) Remove(id uint32) {
	node, ok := s.nodes[id]
	if !ok {
		return
	}
	s.detach(id, node.prio)
	delete(s.nodes, id)
}

// Update changes the RFC 9218 priority of a registered stream.
func (s *Scheduler) Update(id uint32, p Priority) error {
	if p.Urgency > 7 {
		return &ConnectionError{Code: ErrCodeProtocol, Reason: "priority urgency out of range"}
	}
	node, ok := s.nodes[id]
	if !ok {
		return &StateError{StreamID: id, State: StateIdle, Type: FramePriorityUpdate}
	}
	if node.prio == p {
		return nil
	}
	if node.ready {
		s.detach(id, node.prio)
	}
	node.prio = p
	if node.ready {
		s.attach(id, p)
	}
	return nil
}

// SetReady marks a stream as having (or not having) schedulable DATA.
func (s *Scheduler) SetReady(id uint32, ready bool) {
	node, ok := s.nodes[id]
	if !ok || node.ready == ready {
		return
	}
	node.ready = ready
	if ready {
		s.attach(id, node.prio)
	} else {
		s.detach(id, node.prio)
	}
}

func (s *Scheduler) attach(id uint32, p Priority) {
	lvl := &s.levels[p.Urgency]
	if p.Incremental {
		lvl.rr = append(lvl.rr, id)
	} else {
		lvl.fifo = append(lvl.fifo, id)
	}
}

func (s *Scheduler) detach(id uint32, p Priority) {
	lvl := &s.levels[p.Urgency]
	if p.Incremental {
		for i, v := range lvl.rr {
			if v == id {
				tail := append([]uint32(nil), lvl.rr[i+1:]...)
				lvl.rr = append(lvl.rr[:i], tail...)
				if lvl.cursor >= len(lvl.rr) {
					lvl.cursor = 0
				} else if i < lvl.cursor {
					lvl.cursor--
				}
				return
			}
		}
	} else {
		for i, v := range lvl.fifo {
			if v == id {
				tail := append([]uint32(nil), lvl.fifo[i+1:]...)
				lvl.fifo = append(lvl.fifo[:i], tail...)
				return
			}
		}
	}
}

// Next returns the highest-priority ready stream without consulting flow
// control. The state is not advanced until Sent is called.
func (s *Scheduler) Next() (uint32, bool) {
	return s.Choose(func(uint32) bool { return true })
}

// Choose applies the RFC 9218 algorithm, skipping streams for which want reports
// false (typically streams blocked by their own or the connection window). The
// chosen stream keeps its position until Sent acknowledges an emission.
func (s *Scheduler) Choose(want func(id uint32) bool) (uint32, bool) {
	for u := 0; u < 8; u++ {
		lvl := &s.levels[u]
		for _, id := range lvl.fifo {
			if want(id) {
				return id, true
			}
		}
		n := len(lvl.rr)
		for step := 0; step < n; step++ {
			id := lvl.rr[(lvl.cursor+step)%n]
			if want(id) {
				return id, true
			}
		}
	}
	return 0, false
}

// Sent advances scheduling state after a DATA frame was produced for id. A
// non-incremental stream moves to the FIFO tail; an incremental stream advances
// the round-robin cursor.
func (s *Scheduler) Sent(id uint32) {
	node, ok := s.nodes[id]
	if !ok {
		return
	}
	lvl := &s.levels[node.prio.Urgency]
	if node.prio.Incremental {
		if len(lvl.rr) == 0 {
			return
		}
		for i, v := range lvl.rr {
			if v == id {
				lvl.cursor = (i + 1) % len(lvl.rr)
				return
			}
		}
		return
	}
	for i, v := range lvl.fifo {
		if v == id {
			tail := append([]uint32(nil), lvl.fifo[i+1:]...)
			lvl.fifo = append(lvl.fifo[:i], tail...)
			lvl.fifo = append(lvl.fifo, id)
			return
		}
	}
}

// Ready reports whether the scheduler currently has the stream queued.
func (s *Scheduler) Ready(id uint32) bool {
	node, ok := s.nodes[id]
	return ok && node.ready
}

// ParsePriorityField parses an RFC 9218 priority field value such as "u=3, i".
// Unknown parameters are ignored; urgency defaults to 0 and incremental to
// false. An out-of-range urgency yields a PROTOCOL_ERROR.
func ParsePriorityField(field string) (Priority, error) {
	p := Priority{}
	for _, token := range splitCSV(field) {
		key, value, hasValue := splitKV(token)
		switch key {
		case "u":
			if !hasValue {
				return p, &ConnectionError{Code: ErrCodeProtocol, Reason: "priority parameter u requires a value"}
			}
			n, err := strconv.Atoi(value)
			if err != nil || n < 0 || n > 7 {
				return p, &ConnectionError{Code: ErrCodeProtocol, Reason: "priority urgency out of range"}
			}
			p.Urgency = uint8(n)
		case "i":
			if hasValue {
				return p, &ConnectionError{Code: ErrCodeProtocol, Reason: "priority parameter i takes no value"}
			}
			p.Incremental = true
		}
	}
	return p, nil
}

func splitCSV(s string) []string {
	var out []string
	start := 0
	for i := 0; i <= len(s); i++ {
		if i == len(s) || s[i] == ',' {
			token := trimSpace(s[start:i])
			if token != "" {
				out = append(out, token)
			}
			start = i + 1
		}
	}
	return out
}

func splitKV(token string) (key, value string, hasValue bool) {
	for i := 0; i < len(token); i++ {
		if token[i] == '=' {
			return trimSpace(token[:i]), trimSpace(token[i+1:]), true
		}
	}
	return token, "", false
}

func trimSpace(s string) string {
	lo, hi := 0, len(s)
	for lo < hi && isSpace(s[lo]) {
		lo++
	}
	for hi > lo && isSpace(s[hi-1]) {
		hi--
	}
	return s[lo:hi]
}

func isSpace(b byte) bool {
	return b == ' ' || b == '\t'
}
