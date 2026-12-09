package pgstream

import "strings"

// CopyFSM is the direction-neutral copy subprotocol state machine used by a
// Parser. Direction-specific stream construction decides which start message
// is observed; the FSM guarantees that d/c/f cannot arrive outside a copy.
type CopyFSM struct {
	Mode  CopyMode
	State CopyState
}

func (c *CopyFSM) reset() {
	c.Mode = CopyModeNone
	c.State = CopyIdle
}

// begin accepts G/H/W from idle or after a COPY query requested the copy.
func (c *CopyFSM) begin(mode CopyMode, offset int64) error {
	if c.State != CopyIdle && c.State != CopyRequested {
		return protocolError(CodeCopyTransition, ErrCopyTransition, offset,
			"copy response in state %s; a new copy cannot start before ReadyForQuery", c.State)
	}
	c.Mode = mode
	c.State = CopyActive
	return nil
}

// request records a COPY query before the matching response or first block.
func (c *CopyFSM) request(mode CopyMode) {
	if c.State == CopyIdle {
		c.Mode = mode
		c.State = CopyRequested
	}
}

func (c *CopyFSM) data(offset int64) error {
	if c.State != CopyActive && c.State != CopyRequested {
		return protocolError(CodeCopyTransition, ErrCopyTransition, offset,
			"CopyData outside active copy (state %s)", c.State)
	}
	c.State = CopyActive
	return nil
}

func (c *CopyFSM) done(offset int64) error {
	if c.State != CopyActive && c.State != CopyRequested {
		return protocolError(CodeCopyTransition, ErrCopyTransition, offset,
			"CopyDone outside active copy (state %s)", c.State)
	}
	c.State = CopyDone
	return nil
}

func (c *CopyFSM) fail(offset int64) error {
	if c.State != CopyActive && c.State != CopyRequested {
		return protocolError(CodeCopyTransition, ErrCopyTransition, offset,
			"CopyFail outside active copy (state %s)", c.State)
	}
	c.State = CopyFailed
	return nil
}

// commandComplete closes an announced copy when the Done frame is not present
// in the same unidirectional capture.
func (c *CopyFSM) commandComplete() {
	if c.State == CopyActive || c.State == CopyRequested {
		c.State = CopyDone
	}
}

// errorResponse terminates a copy with a protocol error.
func (c *CopyFSM) errorResponse() {
	if c.State == CopyActive || c.State == CopyRequested {
		c.State = CopyFailed
	}
}

// finish checks that an active copy has an explicit terminal frame.
func (c *CopyFSM) finish(offset int64) error {
	if c.State == CopyActive {
		return protocolError(CodeTruncated, ErrTruncated, offset,
			"copy stream ended in active state without CopyDone or CopyFail")
	}
	return nil
}

// detectCopyQuery performs conservative recognition of the simple COPY
// statements that negotiate the copy subprotocol. Whitespace is normalized so
// tabs and newlines between FROM/STDIN are handled like ordinary spaces.
func detectCopyQuery(query string) (CopyMode, bool) {
	normalized := strings.Join(strings.Fields(strings.ToLower(query)), " ")
	if !strings.HasPrefix(normalized, "copy ") {
		return CopyModeNone, false
	}
	switch {
	case strings.Contains(normalized, "from stdin"):
		return CopyModeIn, true
	case strings.Contains(normalized, "to stdout"):
		return CopyModeOut, true
	default:
		return CopyModeNone, false
	}
}
