package rsocket

import "fmt"

// OpenRequestResponse starts a Request-Response interaction and returns the
// locally allocated stream id.
func (s *Session) OpenRequestResponse(metadata, data []byte) (uint32, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return 0, ErrSessionClosed
	}
	if err := s.admitLeaseLocked(); err != nil {
		return 0, err
	}
	// Requester receives exactly one response data payload.
	st, err := s.allocateStream(true, 0, 1)
	if err != nil {
		return 0, err
	}
	if err := s.writeLocked(&RequestResponseFrame{
		StreamID: st.id, Metadata: clone(metadata), Data: clone(data),
	}); err != nil {
		delete(s.streams, st.id)
		return 0, err
	}
	return st.id, nil
}

// OpenRequestStream starts a Request-Stream interaction and returns the
// locally allocated stream id.
func (s *Session) OpenRequestStream(initialN uint32, metadata, data []byte) (uint32, error) {
	if initialN == 0 {
		return 0, ErrZeroRequestN
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return 0, ErrSessionClosed
	}
	if err := s.admitLeaseLocked(); err != nil {
		return 0, err
	}
	// Requester may receive initialN payloads from the stream responder.
	st, err := s.allocateStream(true, 0, int64(initialN))
	if err != nil {
		return 0, err
	}
	if err := s.writeLocked(&RequestStreamFrame{
		StreamID: st.id, InitialN: initialN,
		Metadata: clone(metadata), Data: clone(data),
	}); err != nil {
		delete(s.streams, st.id)
		return 0, err
	}
	return st.id, nil
}

// OpenRequestChannel starts a bidirectional Request-Channel interaction and
// returns the locally allocated stream id.
func (s *Session) OpenRequestChannel(initialN uint32, complete bool, metadata, data []byte) (uint32, error) {
	if initialN == 0 {
		return 0, ErrZeroRequestN
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return 0, ErrSessionClosed
	}
	if err := s.admitLeaseLocked(); err != nil {
		return 0, err
	}
	// Bidirectional channel: both directions start with initialN credit.
	st, err := s.allocateStream(true, int64(initialN), int64(initialN))
	if err != nil {
		return 0, err
	}
	if err := s.writeLocked(&RequestChannelFrame{
		StreamID: st.id, InitialN: initialN, Complete: complete,
		Metadata: clone(metadata), Data: clone(data),
	}); err != nil {
		delete(s.streams, st.id)
		return 0, err
	}
	return st.id, nil
}

// SendPayload sends a data/metadata payload. A data carrying payload consumes
// one Request-N credit; with no credit it is buffered locally instead of being
// over-sent. Metadata-only and COMPLETE-only terminal frames are not buffered.
func (s *Session) SendPayload(streamID uint32, metadata, data []byte, complete bool) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrSessionClosed
	}
	st, ok := s.streams[streamID]
	if !ok {
		return fmt.Errorf("%w: stream %d", ErrUnknownStream, streamID)
	}
	msg := pendingMessage{metadata: clone(metadata), data: clone(data), complete: complete}
	if len(msg.data) > 0 && st.sendCredit <= 0 {
		if len(st.pending) >= s.maxBuffered {
			return ErrBufferLimit
		}
		st.pending = append(st.pending, msg)
		return nil
	}
	if len(msg.data) > 0 {
		st.sendCredit--
	}
	if err := s.writePayloadLocked(st, msg); err != nil {
		return err
	}
	if complete {
		delete(s.streams, streamID)
	}
	return nil
}

func (s *Session) writePayloadLocked(st *streamState, msg pendingMessage) error {
	return s.writeLocked(&PayloadFrame{
		StreamID: st.id,
		Complete: msg.complete,
		Metadata: msg.metadata,
		Data:     msg.data,
	})
}

// Grant sends REQUEST_N to the peer, increasing how many data payloads the
// peer may send on the stream (the local receive credit) with signed 31 bit
// overflow protection.
func (s *Session) Grant(streamID uint32, n uint32) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrSessionClosed
	}
	st, ok := s.streams[streamID]
	if !ok {
		return fmt.Errorf("%w: stream %d", ErrUnknownStream, streamID)
	}
	if n == 0 {
		return ErrZeroRequestN
	}
	credit, err := addCredit(st.receiveCredit, n)
	if err != nil {
		return err
	}
	if err := s.writeLocked(&RequestNFrame{StreamID: streamID, N: n}); err != nil {
		return err
	}
	st.receiveCredit = credit
	return nil
}

func (s *Session) flushLocked(st *streamState) error {
	for len(st.pending) > 0 && st.sendCredit > 0 {
		msg := st.pending[0]
		st.pending = st.pending[1:]
		if len(msg.data) > 0 {
			st.sendCredit--
		}
		if err := s.writePayloadLocked(st, msg); err != nil {
			return err
		}
		if msg.complete {
			delete(s.streams, st.id)
			return nil
		}
	}
	return nil
}

// Cancel sends CANCEL and releases every state associated with the stream.
func (s *Session) Cancel(streamID uint32) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrSessionClosed
	}
	if _, ok := s.streams[streamID]; !ok {
		return fmt.Errorf("%w: stream %d", ErrUnknownStream, streamID)
	}
	if err := s.writeLocked(&CancelFrame{StreamID: streamID}); err != nil {
		return err
	}
	delete(s.streams, streamID)
	s.reasm.Delete(streamID)
	return nil
}

// SendError sends an ERROR frame and releases every state associated with the
// stream. Use stream id 0 for connection level errors.
func (s *Session) SendError(streamID uint32, code ErrorCode, message string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrSessionClosed
	}
	if err := s.writeLocked(&ErrorFrame{
		StreamID: streamID, Code: code, Message: message,
	}); err != nil {
		return err
	}
	if streamID != 0 {
		delete(s.streams, streamID)
		s.reasm.Delete(streamID)
	}
	return nil
}

// GrantLease emits a LEASE frame to the peer. The sender's own lease budget is
// intentionally untouched; admission state is updated by received LEASE
// frames.
func (s *Session) GrantLease(ttlMillis, requests uint32, metadata []byte) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrSessionClosed
	}
	return s.writeLocked(&LeaseFrame{
		TTLMillis: ttlMillis,
		Requests:  requests,
		Metadata:  clone(metadata),
	})
}
