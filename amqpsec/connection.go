package amqpsec

import (
	"encoding/binary"
	"sync"
)

type phase int

const (
	phaseMethod phase = iota
	phaseHeader
	phaseBody
)

type channelState struct {
	open    bool
	closing bool
	phase   phase

	method   Frame
	header   Frame
	bodySize uint64
	received uint64
	body     []byte
}

func (s *channelState) resetContent() {
	s.phase = phaseMethod
	s.method = Frame{}
	s.header = Frame{}
	s.bodySize = 0
	s.received = 0
	s.body = s.body[:0]
}

// Connection is the per-TCP-connection anti-smuggling state machine. It
// combines the raw frame Parser with per-channel isolation: every channel
// independently tracks the Method -> Content-Header -> Content-Body
// sequence, and channel lifecycle gating rejects frames on channels that
// have not completed Channel.Open, are closed, or exceed channel-max.
//
// Connection is safe for concurrent use by multiple goroutines.
type Connection struct {
	mu       sync.Mutex
	parser   *Parser
	chanMax  uint16
	channels map[uint16]*channelState
	failed   error
}

// NewConnection returns a Connection enforcing the negotiated limits in
// cfg. The proxy should populate cfg from the connection.tune /
// connection.tune-ok handshake it supervises.
func NewConnection(cfg Config) *Connection {
	return &Connection{
		parser:   NewParser(cfg),
		chanMax:  cfg.effectiveChannelMax(),
		channels: make(map[uint16]*channelState),
	}
}

// Feed consumes raw bytes from the proxied stream and returns an Event
// for every accepted frame, in wire order. On the first violation it
// returns a *ViolationError, latches it, and every subsequent Feed
// returns the same error: the proxy must block the connection.
func (c *Connection) Feed(data []byte) ([]Event, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.failed != nil {
		return nil, c.failed
	}
	frames, err := c.parser.Feed(data)
	if err != nil {
		c.failed = err
		return nil, err
	}
	var events []Event
	for _, f := range frames {
		if err := c.process(f, &events); err != nil {
			c.failed = err
			return events, err
		}
	}
	return events, nil
}

// Err reports the latched violation that blocked the connection, if any.
func (c *Connection) Err() error {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.failed
}

func (c *Connection) process(f Frame, events *[]Event) error {
	switch f.Type {
	case FrameHeartbeat:
		if f.Channel != 0 {
			return &ViolationError{Kind: KindChannel, Channel: f.Channel, Msg: "heartbeat on non-zero channel"}
		}
		*events = append(*events, Event{Frame: f})
		return nil
	case FrameMethod:
		return c.processMethod(f, events)
	case FrameHeader:
		return c.processHeader(f, events)
	case FrameBody:
		return c.processBody(f, events)
	}
	return &ViolationError{Kind: KindProtocol, Channel: f.Channel, Msg: "unreachable frame type"}
}

func (c *Connection) processMethod(f Frame, events *[]Event) error {
	if len(f.Payload) < 4 {
		return &ViolationError{Kind: KindProtocol, Channel: f.Channel, Msg: "method frame payload shorter than 4 octets"}
	}
	classID := binary.BigEndian.Uint16(f.Payload[0:2])
	methodID := binary.BigEndian.Uint16(f.Payload[2:4])

	if f.Channel == 0 {
		if isContentMethod(classID, methodID) {
			return &ViolationError{Kind: KindChannel, Channel: 0, Msg: "content-bearing method on connection channel 0"}
		}
		*events = append(*events, Event{Frame: f})
		return nil
	}
	if err := c.checkChannelNumber(f.Channel); err != nil {
		return err
	}

	st := c.channels[f.Channel]
	if st == nil || !st.open {
		if classID == classChannel && methodID == methodChannelOpen {
			c.channels[f.Channel] = &channelState{open: true}
			*events = append(*events, Event{Frame: f})
			return nil
		}
		return &ViolationError{Kind: KindChannel, Channel: f.Channel, Msg: "frame on channel that has not completed channel.open"}
	}
	if st.closing {
		if classID == classChannel && methodID == methodChannelCloseOk {
			st.open = false
			st.closing = false
			st.resetContent()
			*events = append(*events, Event{Frame: f})
			return nil
		}
		return &ViolationError{Kind: KindChannel, Channel: f.Channel, Msg: "frame on channel awaiting channel.close-ok"}
	}

	if classID == classChannel {
		switch methodID {
		case methodChannelOpen:
			return &ViolationError{Kind: KindProtocol, Channel: f.Channel, Msg: "channel.open on already open channel"}
		case methodChannelClose:
			if st.phase != phaseMethod {
				return &ViolationError{Kind: KindSmuggling, Channel: f.Channel, Msg: "channel.close before declared content body fully received"}
			}
			st.closing = true
			*events = append(*events, Event{Frame: f})
			return nil
		case methodChannelCloseOk:
			return &ViolationError{Kind: KindProtocol, Channel: f.Channel, Msg: "unexpected channel.close-ok"}
		}
	}

	if st.phase != phaseMethod {
		return &ViolationError{Kind: KindSmuggling, Channel: f.Channel, Msg: "method frame injected before declared content body fully received"}
	}
	if isContentMethod(classID, methodID) {
		st.phase = phaseHeader
		st.method = f
	}
	*events = append(*events, Event{Frame: f})
	return nil
}

func (c *Connection) processHeader(f Frame, events *[]Event) error {
	st, err := c.contentGate(f.Channel)
	if err != nil {
		return err
	}
	if st.phase != phaseHeader {
		return &ViolationError{Kind: KindSmuggling, Channel: f.Channel, Msg: "content header without preceding content-bearing method"}
	}
	if len(f.Payload) < 12 {
		return &ViolationError{Kind: KindProtocol, Channel: f.Channel, Msg: "content header payload shorter than 12 octets"}
	}
	st.header = f
	st.bodySize = binary.BigEndian.Uint64(f.Payload[4:12])
	st.received = 0
	st.body = st.body[:0]

	ev := Event{Frame: f}
	if st.bodySize == 0 {
		ev.Message = &Message{Channel: f.Channel, Method: st.method, Header: st.header}
		st.resetContent()
	} else {
		st.phase = phaseBody
	}
	*events = append(*events, ev)
	return nil
}

func (c *Connection) processBody(f Frame, events *[]Event) error {
	st, err := c.contentGate(f.Channel)
	if err != nil {
		return err
	}
	if st.phase != phaseBody {
		return &ViolationError{Kind: KindSmuggling, Channel: f.Channel, Msg: "content body frame outside method-header-body sequence"}
	}
	st.received += uint64(len(f.Payload))
	if st.received > st.bodySize {
		return &ViolationError{Kind: KindSmuggling, Channel: f.Channel, Msg: "content body bytes exceed declared body-size"}
	}
	st.body = append(st.body, f.Payload...)

	ev := Event{Frame: f}
	if st.received == st.bodySize {
		ev.Message = &Message{
			Channel: f.Channel,
			Method:  st.method,
			Header:  st.header,
			Body:    append([]byte(nil), st.body...),
		}
		st.resetContent()
	}
	*events = append(*events, ev)
	return nil
}

// contentGate enforces channel lifecycle and scope rules for content
// header and body frames.
func (c *Connection) contentGate(channel uint16) (*channelState, error) {
	if channel == 0 {
		return nil, &ViolationError{Kind: KindChannel, Channel: 0, Msg: "content frame on connection channel 0"}
	}
	if err := c.checkChannelNumber(channel); err != nil {
		return nil, err
	}
	st := c.channels[channel]
	if st == nil || !st.open {
		return nil, &ViolationError{Kind: KindChannel, Channel: channel, Msg: "frame on channel that has not completed channel.open"}
	}
	if st.closing {
		return nil, &ViolationError{Kind: KindChannel, Channel: channel, Msg: "frame on channel awaiting channel.close-ok"}
	}
	return st, nil
}

func (c *Connection) checkChannelNumber(channel uint16) error {
	if channel > c.chanMax {
		return &ViolationError{Kind: KindChannel, Channel: channel, Msg: "channel number exceeds negotiated channel-max"}
	}
	return nil
}
