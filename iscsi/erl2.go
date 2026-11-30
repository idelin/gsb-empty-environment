package iscsi

// RegisterTask registers an in-flight task on a connection. Tasks are also
// registered automatically when their command is delivered to the SCSI
// layer; RegisterTask exists so the transport can attach resume checkpoints
// (R2TSN/DataSN) as data transfer progresses.
func (s *Session) RegisterTask(t *Task) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, ok := s.conns[t.CID]; !ok {
		return ErrUnknownConnection
	}
	if existing, ok := s.tasks[t.ITT]; ok {
		// Refresh checkpoints of an already tracked task.
		existing.R2TSN = t.R2TSN
		existing.DataSN = t.DataSN
		existing.CID = t.CID
		return nil
	}
	if t.State != TaskSuspended {
		t.State = TaskActive
	}
	s.tasks[t.ITT] = t
	return nil
}

// Task returns the in-flight task with the given ITT, or nil.
func (s *Session) Task(itt uint32) *Task {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.tasks[itt]
}

// CompleteTask removes a task from the in-flight set, e.g. after its final
// status response has been acknowledged.
func (s *Session) CompleteTask(itt uint32) {
	s.mu.Lock()
	defer s.mu.Unlock()
	delete(s.tasks, itt)
}

// FailConnection marks a connection FAILED and suspends every in-flight
// task holding allegiance to it. Suspended tasks await a TASK REASSIGN on a
// healthy connection of the same session; if none arrives within the
// session task timeout, ReapExpired aborts them.
func (s *Session) FailConnection(cid uint16) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	c, ok := s.conns[cid]
	if !ok {
		return ErrUnknownConnection
	}
	c.State = ConnFailed
	now := s.now()
	for _, t := range s.tasks {
		if t.CID == cid && t.State == TaskActive {
			t.State = TaskSuspended
			t.SuspendedAt = now
		}
	}
	return nil
}

// ReassignTask performs an ERL2 Allegiance Reassignment (RFC 7143 6.2.2,
// TASK REASSIGN): the in-flight task identified by itt, whose allegiance
// connection has FAILED or been DROPPED, is atomically re-attached to the
// healthy connection newCID. Transfer resumes from the recorded R2TSN /
// DataSN checkpoints.
//
// The reassignment is rejected with ErrAllegianceViolation if the origin
// connection is still ACTIVE: a TASK REASSIGN must never hijack a task from
// a healthy connection.
func (s *Session) ReassignTask(itt uint32, newCID uint16) (*Task, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	t, ok := s.tasks[itt]
	if !ok {
		return nil, ErrUnknownTask
	}
	origin, ok := s.conns[t.CID]
	if !ok {
		return nil, ErrUnknownConnection
	}
	if origin.State == ConnActive {
		return nil, ErrAllegianceViolation
	}
	if t.State != TaskSuspended {
		return nil, ErrTaskNotSuspended
	}
	dst, ok := s.conns[newCID]
	if !ok {
		return nil, ErrUnknownConnection
	}
	if dst.State != ConnActive {
		return nil, ErrConnectionNotActive
	}

	// Atomic allegiance transfer: the task resumes on the new connection
	// from its recorded checkpoints.
	t.CID = newCID
	t.State = TaskActive
	t.Reassigned++
	return t, nil
}

// ReapExpired aborts suspended tasks whose recovery timeout (Time2Wait) has
// expired without a successful reassignment, and returns them. Connections
// with no remaining suspended tasks transition from FAILED to DROPPED.
func (s *Session) ReapExpired() []*Task {
	s.mu.Lock()
	defer s.mu.Unlock()

	now := s.now()
	var aborted []*Task
	for itt, t := range s.tasks {
		if t.State == TaskSuspended && now.Sub(t.SuspendedAt) >= s.taskTimeout {
			t.State = TaskAborted
			delete(s.tasks, itt)
			aborted = append(aborted, t)
		}
	}
	for _, c := range s.conns {
		if c.State != ConnFailed {
			continue
		}
		busy := false
		for _, t := range s.tasks {
			if t.CID == c.CID && t.State == TaskSuspended {
				busy = true
				break
			}
		}
		if !busy {
			c.State = ConnDropped
		}
	}
	return aborted
}
