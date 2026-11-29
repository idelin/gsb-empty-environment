package ikev2

import "encoding/binary"

// Header mirrors the 28-byte IKEv2 message header defined in RFC 7296 3.1.
type Header struct {
	InitiatorSPI [8]byte
	ResponderSPI [8]byte
	NextPayload  byte
	Version      byte
	ExchangeType byte
	Flags        byte
	MessageID    uint32
	Length       uint32
}

// IsResponse reports whether the R (response) flag is set.
func (h Header) IsResponse() bool { return h.Flags&FlagResponse != 0 }

// IsInitiator reports whether the I (initiator) flag is set.
func (h Header) IsInitiator() bool { return h.Flags&FlagInitiator != 0 }

// Payload is one decoded generic payload (RFC 7296 3.2). Body contains the
// payload content without its 4-byte generic header.
type Payload struct {
	Type     byte
	Critical bool
	Flags    byte
	Body     []byte
}

// Message is a fully parsed IKEv2 datagram.
type Message struct {
	Header   Header
	Payloads []Payload
	raw      []byte
}

// Raw returns the exact datagram bytes the message was parsed from.
func (m *Message) Raw() []byte { return m.raw }

// FindPayloads returns every payload of the given type in chain order.
func (m *Message) FindPayloads(typ byte) []Payload {
	var out []Payload
	for _, p := range m.Payloads {
		if p.Type == typ {
			out = append(out, p)
		}
	}
	return out
}

var knownPayloads = map[byte]bool{
	PayloadSA: true, PayloadKE: true, PayloadIDi: true, PayloadIDr: true,
	PayloadCERT: true, PayloadCERTREQ: true, PayloadAUTH: true,
	PayloadNonce: true, PayloadNotify: true, PayloadDelete: true,
	PayloadVendorID: true, PayloadTSi: true, PayloadTSr: true,
	PayloadSk: true, PayloadCP: true, PayloadEAP: true, PayloadGSPM: true,
	PayloadIKEFragment: true,
}

// ParseHeader decodes only the fixed 28-byte IKE header and validates version
// plus the relationship between the declared length and the datagram size.
func ParseHeader(packet []byte) (Header, error) {
	var h Header
	if len(packet) == 0 {
		return h, ErrEmptyMessage
	}
	if len(packet) < HeaderLen {
		return h, ErrHeaderTooShort
	}
	copy(h.InitiatorSPI[:], packet[0:8])
	copy(h.ResponderSPI[:], packet[8:16])
	h.NextPayload = packet[16]
	h.Version = packet[17]
	// RFC 7296 3.1: the high nibble is the major version and must be 2.
	if h.Version&0xf0 != 0x20 {
		return h, ErrBadVersion
	}
	h.ExchangeType = packet[18]
	h.Flags = packet[19]
	h.MessageID = binary.BigEndian.Uint32(packet[20:24])
	h.Length = binary.BigEndian.Uint32(packet[24:28])
	if h.Length < HeaderLen || int(h.Length) != len(packet) {
		return h, ErrLengthMismatch
	}
	return h, nil
}

// ParsePayloadChain walks the generic payload chain starting after the header.
// The chain must consume exactly the bytes declared by the header: truncated
// payloads and smuggled trailing bytes are both rejected.
func ParsePayloadChain(h Header, packet []byte) ([]Payload, error) {
	var payloads []Payload
	next := h.NextPayload
	offset := HeaderLen
	total := int(h.Length)
	for next != PayloadNone {
		if offset+GenericPayloadHeaderLen > total {
			return nil, ErrPayloadTruncated
		}
		p := Payload{
			Type:     next,
			Critical: packet[offset+1]&PayloadCritical != 0,
			Flags:    packet[offset+1],
		}
		bodyLen := int(binary.BigEndian.Uint16(packet[offset+2 : offset+4]))
		if bodyLen < GenericPayloadHeaderLen {
			return nil, ErrPayloadTruncated
		}
		end := offset + bodyLen
		if end > total {
			return nil, ErrPayloadTruncated
		}
		// RFC 7296 3.2: a critical bit on an unrecognized payload type forces
		// rejection of the whole message.
		if p.Critical && !knownPayloads[next] {
			return nil, ErrCriticalUnknown
		}
		p.Body = append([]byte(nil), packet[offset+GenericPayloadHeaderLen:end]...)
		payloads = append(payloads, p)
		next = packet[offset]
		offset = end
	}
	if offset != total {
		return nil, ErrTrailingBytes
	}
	return payloads, nil
}

// ParseMessage validates and decodes a complete IKEv2 datagram.
func ParseMessage(packet []byte) (*Message, error) {
	h, err := ParseHeader(packet)
	if err != nil {
		return nil, err
	}
	payloads, err := ParsePayloadChain(h, packet)
	if err != nil {
		return nil, err
	}
	return &Message{
		Header:   h,
		Payloads: payloads,
		raw:      append([]byte(nil), packet...),
	}, nil
}

// AppendRawPayload appends a generic payload (4-byte header plus body) to buf
// and returns the new buffer.
func AppendRawPayload(buf []byte, nextPayload byte, flags byte, body []byte) []byte {
	buf = append(buf, nextPayload, flags)
	var lenBuf [2]byte
	binary.BigEndian.PutUint16(lenBuf[:], uint16(GenericPayloadHeaderLen+len(body)))
	buf = append(buf, lenBuf[:]...)
	return append(buf, body...)
}

// BuildMessage assembles a complete IKEv2 datagram from a header template and
// payload bodies. The header Length and NextPayload fields are filled in.
func BuildMessage(h Header, payloads []Payload) []byte {
	var body []byte
	for i := range payloads {
		next := PayloadNone
		if i+1 < len(payloads) {
			next = payloads[i+1].Type
		}
		body = AppendRawPayload(body, next, payloads[i].Flags, payloads[i].Body)
	}
	h.NextPayload = PayloadNone
	if len(payloads) > 0 {
		h.NextPayload = payloads[0].Type
	}
	h.Length = uint32(HeaderLen + len(body))
	packet := make([]byte, HeaderLen, HeaderLen+len(body))
	copy(packet[0:8], h.InitiatorSPI[:])
	copy(packet[8:16], h.ResponderSPI[:])
	packet[16] = h.NextPayload
	packet[17] = h.Version
	packet[18] = h.ExchangeType
	packet[19] = h.Flags
	binary.BigEndian.PutUint32(packet[20:24], h.MessageID)
	binary.BigEndian.PutUint32(packet[24:28], h.Length)
	return append(packet, body...)
}
