package rsocket

import "fmt"

// Handle processes one complete encoded wire frame, including fragment
// reassembly, stream id validation, Request-N accounting and terminal stream
// cleanup. The returned frame is the fully reassembled logical frame; it is
// nil while fragments are still being accumulated.
func (s *Session) Handle(wire []byte) (Frame, error) {
	frame, err := s.reasm.Offer(wire)
	if err != nil || frame == nil {
		return frame, err
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return nil, ErrSessionClosed
	}

	switch f := frame.(type) {
	case *SetupFrame:
		s.setup = f
		if f.Lease && !s.leaseOn {
			s.leaseOn = true
			s.lease = NewLeaseState(s.clock)
		}

	case *LeaseFrame:
		if !s.leaseOn || s.lease == nil {
			s.leaseOn = true
			s.lease = NewLeaseState(s.clock)
		}
		s.lease.Grant(f.TTLMillis, f.Requests)

	case *KeepaliveFrame:
		if f.Respond {
			resp := &KeepaliveFrame{Respond: false, LastRcv: f.LastRcv, Data: f.Data}
			if err := s.writeLocked(resp); err != nil {
				return nil, err
			}
		}

	case *RequestResponseFrame:
		// Responder may send one response; it also receives exactly one data
		// payload on this interaction.
		if err := s.acceptRemoteStream(f.StreamID, 1, 1); err != nil {
			return nil, err
		}

	case *RequestStreamFrame:
		if f.InitialN == 0 {
			return nil, ErrZeroRequestN
		}
		// The initialN value grants the responder its initial send credit.
		if err := s.acceptRemoteStream(f.StreamID, 0, int64(f.InitialN)); err != nil {
			return nil, err
		}

	case *RequestChannelFrame:
		if f.InitialN == 0 {
			return nil, ErrZeroRequestN
		}
		// Bidirectional channel: both sides may send initialN data payloads.
		if err := s.acceptRemoteStream(f.StreamID, int64(f.InitialN), int64(f.InitialN)); err != nil {
			return nil, err
		}

	case *RequestNFrame:
		st, ok := s.streams[f.StreamID]
		if !ok {
			return nil, fmt.Errorf("%w: stream %d", ErrUnknownStream, f.StreamID)
		}
		// REQUEST_N credits the peer's allowed receives, which equals this
		// endpoint's allowed sends. It raises the local send credit; the local
		// receive budget is tracked separately through outbound Grant calls.
		credit, err := addCredit(st.sendCredit, f.N)
		if err != nil {
			return nil, err
		}
		st.sendCredit = credit
		if err := s.flushLocked(st); err != nil {
			return nil, err
		}

	case *CancelFrame:
		delete(s.streams, f.StreamID)
		s.reasm.Delete(f.StreamID)

	case *ErrorFrame:
		delete(s.streams, f.StreamID)
		s.reasm.Delete(f.StreamID)

	case *PayloadFrame:
		st, ok := s.streams[f.StreamID]
		if !ok {
			return nil, fmt.Errorf("%w: stream %d", ErrUnknownStream, f.StreamID)
		}
		if len(f.Data) > 0 {
			if st.receiveCredit <= 0 {
				return nil, fmt.Errorf("%w: data on stream %d", ErrNoCredit, f.StreamID)
			}
			st.receiveCredit--
		}
		if f.Complete {
			delete(s.streams, f.StreamID)
			s.reasm.Delete(f.StreamID)
		}
	}
	return frame, nil
}

func (s *Session) acceptRemoteStream(id uint32, initialReceive, initialSend int64) error {
	if err := s.checkRemoteID(id); err != nil {
		return err
	}
	if _, exists := s.streams[id]; exists {
		return fmt.Errorf("%w: duplicate stream %d", ErrIllegalStream, id)
	}
	s.streams[id] = &streamState{
		id:            id,
		initiatedByMe: false,
		sendCredit:    initialSend,
		receiveCredit: initialReceive,
	}
	return nil
}
