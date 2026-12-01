package h2state

// window is an RFC 9113 flow-control window. The available space is a signed
// 32-bit value because an INITIAL_WINDOW_SIZE change (RFC 9113 6.9.2) can drive
// a stream window below zero; the endpoint must then stop sending until enough
// WINDOW_UPDATE frames have healed the deficit.
type window struct {
	// available is the remaining send credit. Negative means the stream is
	// blocked waiting for WINDOW_UPDATE.
	available int64
	// consumed is the receive-side data that has not yet been returned to the
	// sender via WINDOW_UPDATE.
	consumed int64
}

// grantSend applies a WINDOW_UPDATE increment to the send side. It returns
// FLOW_CONTROL_ERROR when the window would exceed 2^31-1 (RFC 9113 6.9.1).
func (w *window) grantSend(increment uint32) error {
	if increment == 0 {
		return &ConnectionError{Code: ErrCodeProtocol, Reason: "WINDOW_UPDATE increment is zero"}
	}
	next := w.available + int64(increment)
	if next > MaxWindowSize {
		return &ConnectionError{Code: ErrCodeFlowControl, Reason: "flow-control window overflow"}
	}
	w.available = next
	return nil
}

// takeSend reserves send credit. It returns the amount actually available.
func (w *window) takeSend(max int64) int64 {
	if w.available <= 0 || max <= 0 {
		return 0
	}
	if max > w.available {
		max = w.available
	}
	w.available -= max
	return max
}

// adjustInitial applies the delta from an INITIAL_WINDOW_SIZE settings change to
// a send window. A negative delta is allowed to drive the window negative, but
// the resulting window must never grow past 2^31-1.
func (w *window) adjustInitial(delta int64) error {
	next := w.available + delta
	if next > MaxWindowSize {
		return &ConnectionError{Code: ErrCodeFlowControl, Reason: "INITIAL_WINDOW_SIZE window overflow"}
	}
	w.available = next
	return nil
}

// accountReceive reserves receive credit. It reports FLOW_CONTROL_ERROR when
// the peer sends more data than the outstanding window (RFC 9113 8.1.1).
func (w *window) accountReceive(length int) error {
	next := w.available - int64(length)
	if next < 0 {
		return &ConnectionError{Code: ErrCodeFlowControl, Reason: "receive flow-control window exceeded"}
	}
	w.available = next
	w.consumed += int64(length)
	return nil
}

// releaseReceive restores receive credit consumed by the application and returns
// the amount that must be reported to the peer in a WINDOW_UPDATE frame.
func (w *window) releaseReceive() int64 {
	n := w.consumed
	w.consumed = 0
	w.available += n
	return n
}
