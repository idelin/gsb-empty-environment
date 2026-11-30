package iscsi

import "sort"

// Connection is one TCP connection bound to a session. Each connection owns
// an independent, monotonically increasing StatSN sequence and a buffer of
// status responses that have not yet been acknowledged by the initiator's
// ExpStatSN, retained for ERL1/ERL2 SNACK retransmission.
type Connection struct {
	CID   uint16
	State ConnState

	nextStatSN uint32
	unacked    map[uint32]*Response // retained responses keyed by StatSN
}

// AddConnection binds a new connection with the given CID to the session.
// Its StatSN sequence starts at 0.
func (s *Session) AddConnection(cid uint16) (*Connection, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, ok := s.conns[cid]; ok {
		return nil, ErrDuplicateConnection
	}
	c := &Connection{
		CID:     cid,
		State:   ConnActive,
		unacked: make(map[uint32]*Response),
	}
	s.conns[cid] = c
	return c, nil
}

// Connection returns the connection with the given CID, or nil.
func (s *Session) Connection(cid uint16) *Connection {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.conns[cid]
}

// SendResponse assigns the next per-connection StatSN to a response for the
// given ITT, retains it for acknowledgement/SNACK, and returns it ready to
// be written to the wire. The connection must be active.
func (s *Session) SendResponse(cid uint16, itt uint32, data []byte) (*Response, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	c, ok := s.conns[cid]
	if !ok {
		return nil, ErrUnknownConnection
	}
	if c.State != ConnActive {
		return nil, ErrConnectionNotActive
	}
	r := &Response{StatSN: c.nextStatSN, ITT: itt, Data: data}
	c.unacked[r.StatSN] = r
	c.nextStatSN++
	return r, nil
}

// AckResponses processes the ExpStatSN field of an incoming PDU: every
// retained response with StatSN < expStatSN (RFC 1982 comparison) is
// cumulatively acknowledged and dropped from the retransmission buffer.
func (s *Session) AckResponses(cid uint16, expStatSN uint32) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	c, ok := s.conns[cid]
	if !ok {
		return ErrUnknownConnection
	}
	for statSN := range c.unacked {
		if SerialLess(statSN, expStatSN) {
			delete(c.unacked, statSN)
		}
	}
	return nil
}

// SnackRetransmit answers a Status SNACK request: it returns the retained
// responses whose StatSN lies in [begRun, begRun+runLength), ordered by
// RFC 1982 serial order starting at begRun. Already-acknowledged (missing)
// sequence numbers are simply absent from the result. Retransmission does
// not consume new StatSN values.
func (s *Session) SnackRetransmit(cid uint16, begRun, runLength uint32) ([]*Response, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	c, ok := s.conns[cid]
	if !ok {
		return nil, ErrUnknownConnection
	}
	var out []*Response
	for i := uint32(0); i < runLength; i++ {
		if r, ok := c.unacked[begRun+i]; ok {
			out = append(out, r)
		}
	}
	sort.Slice(out, func(i, j int) bool {
		return SerialLess(out[i].StatSN, out[j].StatSN)
	})
	return out, nil
}

// UnackedResponses returns the number of retained, unacknowledged responses
// on a connection.
func (s *Session) UnackedResponses(cid uint16) int {
	s.mu.Lock()
	defer s.mu.Unlock()
	c, ok := s.conns[cid]
	if !ok {
		return 0
	}
	return len(c.unacked)
}
