package h2state

// OpenStream creates a locally initiated stream. Identifiers follow the
// endpoint role (odd for clients, even for servers) and are strictly
// increasing. After a local or remote GOAWAY new streams are refused.
func (c *Conn) OpenStream(p Priority) (*Stream, error) {
	if c.goawaySent || c.goawayReceived {
		return nil, ErrShuttingDown
	}
	if uint32(c.activeLocal) >= c.peerSettings.MaxConcurrentStreams {
		return nil, ErrTooManyStreams
	}
	id := c.nextLocalID
	c.nextLocalID += 2
	st := newStream(id, c.peerSettings.InitialWindowSize)
	st.prio = p
	c.streams[id] = st
	c.countActivate(id)
	if err := c.scheduler.Add(id, p, false); err != nil {
		return nil, err
	}
	return st, nil
}

// QueueData buffers application data for later emission by SendAvailable.
// endStream marks the final chunk; the stream moves half-closed only once the
// buffered data has actually been sent.
func (c *Conn) QueueData(id uint32, data []byte, endStream bool) error {
	st, ok := c.streams[id]
	if !ok {
		return ErrStreamNotWritable
	}
	if st.state != StateOpen && st.state != StateHalfClosedRemote {
		return ErrStreamNotWritable
	}
	st.queued = append(st.queued, data...)
	if endStream {
		st.endStream = true
	}
	c.scheduler.SetReady(id, true)
	return nil
}

// SetPriority updates the RFC 9218 priority of a local or remote stream,
// typically after receiving a PRIORITY_UPDATE frame.
func (c *Conn) SetPriority(id uint32, p Priority) error {
	if p.Urgency > 7 {
		return &ConnectionError{Code: ErrCodeProtocol, Reason: "priority urgency out of range"}
	}
	st, ok := c.streams[id]
	if !ok {
		return &StateError{StreamID: id, State: StateIdle, Type: FramePriorityUpdate}
	}
	st.prio = p
	return c.scheduler.Update(id, p)
}

// SendAvailable produces as many DATA frames as the connection and stream
// flow-control windows currently allow, following the RFC 9218 scheduler.
// Each emitted frame never exceeds the peer MAX_FRAME_SIZE minus framing, and
// the stream round-robin cursor advances only after a real emission.
func (c *Conn) SendAvailable() []*RawFrame {
	var out []*RawFrame
	maxPayload := int64(c.peerSettings.MaxFrameSize)
	for c.connSend.available > 0 {
		id, ok := c.scheduler.Choose(func(candidate uint32) bool {
			st, exists := c.streams[candidate]
			if !exists || len(st.queued) == 0 || st.send.available <= 0 {
				return false
			}
			return true
		})
		if !ok {
			break
		}
		st := c.streams[id]
		limit := maxPayload
		if limit > c.connSend.available {
			limit = c.connSend.available
		}
		if limit > st.send.available {
			limit = st.send.available
		}
		if int64(len(st.queued)) < limit {
			limit = int64(len(st.queued))
		}
		if limit <= 0 {
			break
		}
		chunk := make([]byte, limit)
		copy(chunk, st.queued[:limit])
		st.queued = st.queued[limit:]
		c.connSend.takeSend(limit)
		st.send.takeSend(limit)

		endStream := st.endStream && len(st.queued) == 0
		out = append(out, DataFrame(id, chunk, endStream))
		c.scheduler.Sent(id)
		if endStream {
			st.applyLocalEndStream()
			st.endStream = false
			c.scheduler.SetReady(id, false)
			if st.state == StateClosed {
				c.countDeactivate(st)
				c.scheduler.Remove(id)
			}
			continue
		}
		if len(st.queued) == 0 {
			c.scheduler.SetReady(id, false)
		}
	}
	return out
}

// ReleaseReceived returns consumed receive-side data. It emits the required
// WINDOW_UPDATE frames: one connection-level frame and one frame per stream
// whose accumulated credit is positive.
func (c *Conn) ReleaseReceived(streamIDs ...uint32) []*RawFrame {
	out := make([]*RawFrame, 0, len(streamIDs)+1)
	connCredit := c.connRecv.releaseReceive()
	if connCredit > 0 {
		out = append(out, WindowUpdateFrame(0, uint32(connCredit)))
	}
	for _, id := range streamIDs {
		st, ok := c.streams[id]
		if !ok {
			continue
		}
		credit := st.recv.releaseReceive()
		if credit > 0 {
			out = append(out, WindowUpdateFrame(id, uint32(credit)))
		}
	}
	return out
}

// DrainPending returns control frames queued by the state machine
// (RST_STREAM, GOAWAY, SETTINGS/PING acknowledgements) and clears the queue.
func (c *Conn) DrainPending() []*RawFrame {
	out := c.pending
	c.pending = nil
	return out
}

// Shutdown starts graceful shutdown: a GOAWAY with the last fully processed
// peer identifier is queued, streams up to that id remain drainable and new
// local streams are refused. Subsequent calls are idempotent.
func (c *Conn) Shutdown(code ErrorCode) *RawFrame {
	if c.goawaySent {
		return nil
	}
	c.goawaySent = true
	frame := GoAwayFrame(c.lastProcessedPeer, code, nil)
	c.pending = append(c.pending, frame)
	return frame
}

// Reset abandons a local stream, queuing RST_STREAM and closing it.
func (c *Conn) Reset(id uint32, code ErrorCode) (*RawFrame, error) {
	st, ok := c.streams[id]
	if !ok || st.state == StateIdle {
		return nil, &StateError{StreamID: id, State: StateIdle, Type: FrameRSTStream}
	}
	frame := RSTStreamFrame(id, code)
	c.pending = append(c.pending, frame)
	st.close(code)
	c.countDeactivate(st)
	c.scheduler.Remove(id)
	return frame, nil
}

// AdvertiseSettings queues a local SETTINGS frame for the peer. The values are
// stored so that the receive-side window and frame-size limits take effect.
func (c *Conn) AdvertiseSettings(settings ...Setting) *RawFrame {
	for _, s := range settings {
		if s.ID == SettingInitialWindowSize {
			delta := int64(s.Value) - int64(c.localSettings.InitialWindowSize)
			for _, st := range c.streams {
				if st.state == StateIdle || st.state == StateClosed {
					continue
				}
				st.recv.available += delta
			}
		}
		c.localSettings.apply(s.ID, s.Value)
	}
	frame := SettingsFrame(false, settings...)
	c.pending = append(c.pending, frame)
	return frame
}

// GrantLocalWindowUpdate enqueues a WINDOW_UPDATE frame and replenishes the
// local receive-side windows for the connection and, when non-zero, a stream.
func (c *Conn) GrantLocalWindowUpdate(streamID uint32, increment uint32) (*RawFrame, error) {
	if increment == 0 {
		return nil, &ConnectionError{Code: ErrCodeProtocol, Reason: "zero WINDOW_UPDATE increment"}
	}
	if streamID == 0 {
		if c.connRecv.available+int64(increment) > MaxWindowSize {
			return nil, &ConnectionError{Code: ErrCodeFlowControl, Reason: "receive window overflow"}
		}
		c.connRecv.available += int64(increment)
	} else {
		st, ok := c.streams[streamID]
		if !ok {
			return nil, &StateError{StreamID: streamID, State: StateIdle, Type: FrameWindowUpdate}
		}
		if st.recv.available+int64(increment) > MaxWindowSize {
			return nil, &ConnectionError{Code: ErrCodeFlowControl, Reason: "stream receive window overflow"}
		}
		st.recv.available += int64(increment)
	}
	frame := WindowUpdateFrame(streamID, increment)
	c.pending = append(c.pending, frame)
	return frame, nil
}
