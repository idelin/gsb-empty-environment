package bmp

import "net"

// PeerUpNotification (RFC 7854 section 3.5).
type PeerUpNotification struct {
	Peer       PeerHeader
	LocalAddr  net.IP
	LocalPort  uint16
	RemotePort uint16
	SentOpen   *BGPMessage
	RecvOpen   *BGPMessage
	InfoTLVs   []TLV
}

// PeerDown reason codes (RFC 7854 section 3.6).
const (
	PeerDownLocalSystemClosed    uint8 = 1
	PeerDownLocalNoNotification  uint8 = 2
	PeerDownRemoteNotification   uint8 = 3
	PeerDownRemoteNoNotification uint8 = 4
	PeerDownPeerDeconfigured     uint8 = 5
)

// PeerDownNotification (RFC 7854 section 3.6).
type PeerDownNotification struct {
	Peer         PeerHeader
	Reason       uint8
	Notification *BGPMessage // populated for reasons 1 and 3
}

// RouteMonitoringMessage wraps one BGP UPDATE for one peer/view (section 3.7).
type RouteMonitoringMessage struct {
	Peer PeerHeader
	BGP  *BGPMessage
}

func decodePeerUp(ph PeerHeader, body []byte) (*PeerUpNotification, error) {
	if len(body) < 42 {
		return nil, ErrTruncated
	}
	m := &PeerUpNotification{Peer: ph}
	if ph.Flags.IPv6() {
		m.LocalAddr = net.IP(append([]byte(nil), body[0:16]...))
	} else {
		if !allZero(body[0:12]) {
			return nil, ErrInvalidFlags
		}
		m.LocalAddr = net.IPv4(body[12], body[13], body[14], body[15]).To4()
	}
	m.LocalPort = be.Uint16(body[16:18])
	m.RemotePort = be.Uint16(body[18:20])
	var err error
	if m.SentOpen, err = decodeOpenBGP(body[20:]); err != nil {
		return nil, err
	}
	off := 20 + len(m.SentOpen.Raw)
	if off >= len(body) {
		return nil, ErrTruncated
	}
	if m.RecvOpen, err = decodeOpenBGP(body[off:]); err != nil {
		return nil, err
	}
	off += len(m.RecvOpen.Raw)
	if off > len(body) {
		return nil, ErrTruncated
	}
	m.InfoTLVs, err = decodeTLVs(body[off:])
	if err != nil {
		return nil, err
	}
	return m, nil
}

func decodeOpenBGP(b []byte) (*BGPMessage, error) {
	msg, err := decodeBGPMessage(b)
	if err != nil {
		return nil, err
	}
	if msg.Type != BGPTypeOpen {
		return nil, ErrInvalidBGPType
	}
	return msg, nil
}

func decodePeerDown(ph PeerHeader, body []byte) (*PeerDownNotification, error) {
	if len(body) < 1 {
		return nil, ErrTruncated
	}
	m := &PeerDownNotification{Peer: ph, Reason: body[0]}
	payload := body[1:]
	switch m.Reason {
	case PeerDownLocalSystemClosed, PeerDownRemoteNotification:
		if len(payload) == 0 {
			return nil, ErrInvalidReason
		}
		msg, err := decodeBGPMessage(payload)
		if err != nil {
			return nil, err
		}
		if msg.Type != BGPTypeNotification || len(payload) != len(msg.Raw) {
			return nil, ErrInvalidBGPType
		}
		m.Notification = msg
	case PeerDownLocalNoNotification, PeerDownRemoteNoNotification, PeerDownPeerDeconfigured:
		if len(payload) != 0 {
			return nil, ErrInvalidReason
		}
	default:
		return nil, ErrInvalidReason
	}
	return m, nil
}

func decodeRouteMonitoring(ph PeerHeader, body []byte) (*RouteMonitoringMessage, error) {
	if len(body) == 0 {
		return nil, ErrEmptyMessage
	}
	msg, err := decodeBGPMessage(body)
	if err != nil {
		return nil, err
	}
	if msg.Type != BGPTypeUpdate {
		return nil, ErrInvalidBGPType
	}
	if len(body) != len(msg.Raw) {
		return nil, ErrLength
	}
	return &RouteMonitoringMessage{Peer: ph, BGP: msg}, nil
}

func (m *PeerUpNotification) encode() []byte {
	infoLen := tlvEncodedLen(m.InfoTLVs)
	bodyLen := 20 + len(m.SentOpen.Raw) + len(m.RecvOpen.Raw) + infoLen
	total := CommonHeaderLen + PeerHeaderLen + bodyLen
	buf := make([]byte, total)
	encodeCommonHeader(buf, uint32(total), MsgPeerUp)
	if err := m.Peer.encode(buf[CommonHeaderLen:]); err != nil {
		panic(err)
	}
	off := CommonHeaderLen + PeerHeaderLen
	if m.Peer.Flags.IPv6() {
		copy(buf[off:off+16], m.LocalAddr.To16())
	} else {
		copy(buf[off+12:off+16], m.LocalAddr.To4())
	}
	be.PutUint16(buf[off+16:], m.LocalPort)
	be.PutUint16(buf[off+18:], m.RemotePort)
	off += 20
	off += copy(buf[off:], m.SentOpen.Raw)
	off += copy(buf[off:], m.RecvOpen.Raw)
	encodeTLVs(buf[off:], m.InfoTLVs)
	return buf
}

func (m *PeerDownNotification) encode() []byte {
	extra := 0
	if m.Notification != nil {
		extra = len(m.Notification.Raw)
	}
	total := CommonHeaderLen + PeerHeaderLen + 1 + extra
	buf := make([]byte, total)
	encodeCommonHeader(buf, uint32(total), MsgPeerDown)
	if err := m.Peer.encode(buf[CommonHeaderLen:]); err != nil {
		panic(err)
	}
	off := CommonHeaderLen + PeerHeaderLen
	buf[off] = m.Reason
	off++
	if m.Notification != nil {
		copy(buf[off:], m.Notification.Raw)
	}
	return buf
}

func (m *RouteMonitoringMessage) encode() []byte {
	total := CommonHeaderLen + PeerHeaderLen + len(m.BGP.Raw)
	buf := make([]byte, total)
	encodeCommonHeader(buf, uint32(total), MsgRouteMonitoring)
	if err := m.Peer.encode(buf[CommonHeaderLen:]); err != nil {
		panic(err)
	}
	copy(buf[CommonHeaderLen+PeerHeaderLen:], m.BGP.Raw)
	return buf
}
