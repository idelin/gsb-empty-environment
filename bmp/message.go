package bmp

import (
	"bufio"
	"io"
)

// Message is a decoded BMP v3 message with exactly one payload populated.
type Message struct {
	Header       CommonHeader
	Initiation   *InitiationMessage
	Termination  *TerminationMessage
	PeerUp       *PeerUpNotification
	PeerDown     *PeerDownNotification
	RouteMonitor *RouteMonitoringMessage
	Stats        *StatsReport
}

// Decode parses one complete BMP v3 message. The input must hold exactly one
// message; trailing bytes are rejected so callers cannot lose framing.
func Decode(b []byte) (*Message, error) {
	ch, err := decodeCommonHeader(b)
	if err != nil {
		return nil, err
	}
	if int(ch.Length) != len(b) {
		return nil, ErrLength
	}
	return decodeAfterHeader(ch, b[CommonHeaderLen:])
}

func decodeAfterHeader(ch CommonHeader, body []byte) (*Message, error) {
	m := &Message{Header: ch}
	switch ch.Type {
	case MsgInitiation:
		msg, err := decodeInitiation(body)
		if err != nil {
			return nil, err
		}
		m.Initiation = msg
	case MsgTermination:
		msg, err := decodeTermination(body)
		if err != nil {
			return nil, err
		}
		m.Termination = msg
	case MsgPeerUp, MsgPeerDown, MsgRouteMonitoring, MsgStatsReport:
		if len(body) < PeerHeaderLen {
			return nil, ErrTruncated
		}
		ph, err := decodePeerHeader(body[:PeerHeaderLen])
		if err != nil {
			return nil, err
		}
		rest := body[PeerHeaderLen:]
		switch ch.Type {
		case MsgPeerUp:
			if ph.PeerType == PeerTypeLocRIB {
				return nil, ErrInvalidTransition
			}
			msg, err := decodePeerUp(ph, rest)
			if err != nil {
				return nil, err
			}
			m.PeerUp = msg
		case MsgPeerDown:
			if ph.PeerType == PeerTypeLocRIB {
				return nil, ErrInvalidTransition
			}
			msg, err := decodePeerDown(ph, rest)
			if err != nil {
				return nil, err
			}
			m.PeerDown = msg
		case MsgRouteMonitoring:
			msg, err := decodeRouteMonitoring(ph, rest)
			if err != nil {
				return nil, err
			}
			m.RouteMonitor = msg
		case MsgStatsReport:
			msg, err := decodeStats(ph, rest)
			if err != nil {
				return nil, err
			}
			m.Stats = msg
		}
	default:
		return nil, ErrUnknownMessageType
	}
	return m, nil
}

// Encode serializes the message to the BMP v3 wire format.
func (m *Message) Encode() ([]byte, error) {
	var payloads int
	if m.Initiation != nil {
		payloads++
	}
	if m.Termination != nil {
		payloads++
	}
	if m.PeerUp != nil {
		payloads++
	}
	if m.PeerDown != nil {
		payloads++
	}
	if m.RouteMonitor != nil {
		payloads++
	}
	if m.Stats != nil {
		payloads++
	}
	if payloads == 0 {
		return nil, ErrEmptyMessage
	}
	if payloads > 1 {
		return nil, ErrMultiplePayloads
	}
	switch {
	case m.Initiation != nil:
		return encodeSimple(MsgInitiation, m.Initiation.bodyLen(), m.Initiation.encodeBody), nil
	case m.Termination != nil:
		return encodeSimple(MsgTermination, m.Termination.bodyLen(), m.Termination.encodeBody), nil
	case m.PeerUp != nil:
		return m.PeerUp.encode(), nil
	case m.PeerDown != nil:
		return m.PeerDown.encode(), nil
	case m.RouteMonitor != nil:
		return m.RouteMonitor.encode(), nil
	default:
		return m.Stats.encode(), nil
	}
}

func encodeSimple(msgType uint8, bodyLen int, writeBody func([]byte) int) []byte {
	total := CommonHeaderLen + bodyLen
	buf := make([]byte, total)
	encodeCommonHeader(buf, uint32(total), msgType)
	writeBody(buf[CommonHeaderLen:])
	return buf
}

// Reader frames and decodes BMP messages from a byte stream such as a TCP
// connection. All malformed messages are returned as errors and framing is
// abandoned for that message.
type Reader struct {
	r *bufio.Reader
}

// NewReader wraps an input stream.
func NewReader(r io.Reader) *Reader {
	return &Reader{r: bufio.NewReader(r)}
}

// ReadMessage reads and decodes the next complete BMP message.
func (r *Reader) ReadMessage() (*Message, error) {
	header := make([]byte, CommonHeaderLen)
	if _, err := io.ReadFull(r.r, header); err != nil {
		return nil, err
	}
	ch, err := decodeCommonHeader(header)
	if err != nil {
		return nil, err
	}
	rest := make([]byte, ch.Length-CommonHeaderLen)
	if _, err := io.ReadFull(r.r, rest); err != nil {
		return nil, err
	}
	return decodeAfterHeader(ch, rest)
}
