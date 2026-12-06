package gdoi

import (
	"bytes"
	"encoding/binary"
	"fmt"
)

// ParsePayloadChain parses a chain that begins directly with a generic GDOI
// payload header. first is the type of that first payload; subsequent types
// come from each payload's Next Payload field.
func ParsePayloadChain(data []byte, first PayloadType) ([]Payload, error) {
	if len(data) == 0 {
		return nil, wrap(ErrMalformed, "empty payload chain")
	}
	if !knownPayload(first) {
		return nil, wrap(ErrUnsupported, "first payload type %d", uint8(first))
	}
	payloads := make([]Payload, 0, 8)
	off := 0
	typ := first
	for {
		if off == len(data) {
			if typ != PayloadNone {
				return nil, wrap(ErrMalformed, "chain ends before payload %s", typ)
			}
			return payloads, nil
		}
		if len(data)-off < payloadHeaderLen {
			return nil, wrap(ErrMalformed, "truncated payload header at offset %d", off)
		}
		next := PayloadType(data[off])
		payloadLen := int(binary.BigEndian.Uint16(data[off+2 : off+4]))
		if payloadLen < payloadHeaderLen {
			return nil, wrap(ErrMalformed, "payload %s has length %d", typ, payloadLen)
		}
		if payloadLen > len(data)-off {
			return nil, wrap(ErrMalformed, "payload %s overruns message", typ)
		}
		if next != PayloadNone && !knownPayload(next) {
			return nil, wrap(ErrUnsupported, "unsupported next payload %d", uint8(next))
		}
		payloads = append(payloads, Payload{
			Type:   typ,
			Next:   next,
			Body:   data[off+payloadHeaderLen : off+payloadLen],
			Raw:    data[off : off+payloadLen],
			Offset: off,
		})
		off += payloadLen
		if next == PayloadNone {
			if off != len(data) {
				return nil, wrap(ErrMalformed, "trailing octets after final payload")
			}
			return payloads, nil
		}
		typ = next
	}
}

// ParsePayloads is the generic form of ParsePayloadChain.
func ParsePayloads(data []byte, first PayloadType) ([]Payload, error) {
	return ParsePayloadChain(data, first)
}

func knownPayload(t PayloadType) bool {
	switch t {
	case PayloadSA, PayloadID, PayloadHash, PayloadSIG, PayloadSAK,
		PayloadSAT, PayloadKD, PayloadSEQ, PayloadGAP:
		return true
	default:
		return false
	}
}

// MarshalPayload returns one payload with the specified next type.
func MarshalPayload(next, typ PayloadType, body []byte) ([]byte, error) {
	if !knownPayload(typ) {
		return nil, fmt.Errorf("%w: payload type %d", ErrUnsupported, uint8(typ))
	}
	length := payloadHeaderLen + len(body)
	if length > 0xffff {
		return nil, fmt.Errorf("%w: payload too large", ErrMalformed)
	}
	out := make([]byte, length)
	out[0] = byte(next)
	binary.BigEndian.PutUint16(out[2:4], uint16(length))
	copy(out[4:], body)
	return out, nil
}

// MarshalPayloads concatenates payloads. Type/Next fields are filled
// sequentially and the final Next Payload is zero.
func MarshalPayloads(payloads ...Payload) ([]byte, error) {
	return MarshalPayloadsWithNext(PayloadNone, payloads...)
}

// MarshalPayloadsWithNext concatenates payloads and points the final Next
// Payload at lastNext. This is useful when a SIG payload will be appended.
func MarshalPayloadsWithNext(lastNext PayloadType, payloads ...Payload) ([]byte, error) {
	var out bytes.Buffer
	for i, p := range payloads {
		next := lastNext
		if i+1 < len(payloads) {
			next = payloads[i+1].Type
		}
		enc, err := MarshalPayload(next, p.Type, p.Body)
		if err != nil {
			return nil, err
		}
		out.Write(enc)
	}
	return out.Bytes(), nil
}

func parseISAKMPHeader(data []byte) (*ISAKMPHeader, bool, error) {
	if len(data) < isakmpHeaderLen {
		return nil, false, nil
	}
	// A bare payload chain has arbitrary bytes in the header-sized region.
	// Require all the GDOI header invariants to avoid false positives.
	version := data[17]
	exchange := data[18]
	declared := binary.BigEndian.Uint32(data[24:28])
	if (version != 0x10 && version != 0x11) ||
		(exchange != ExchangeGroupKeyPull && exchange != ExchangeGroupKeyPush) ||
		int(declared) != len(data) {
		return nil, false, nil
	}
	next := PayloadType(data[16])
	if !knownPayload(next) {
		return nil, false, nil
	}
	h := &ISAKMPHeader{
		NextPayload:  next,
		Version:      version,
		ExchangeType: exchange,
		Flags:        data[19],
		MessageID:    binary.BigEndian.Uint32(data[20:24]),
		Length:       declared,
	}
	copy(h.InitiatorCookie[:], data[0:8])
	copy(h.ResponderCookie[:], data[8:16])
	return h, true, nil
}

func parseMessageChain(data []byte, exchange uint8, fallbackFirst PayloadType) ([]Payload, *ISAKMPHeader, error) {
	if len(data) == 0 {
		return nil, nil, wrap(ErrMalformed, "empty message")
	}
	header, hasHeader, err := parseISAKMPHeader(data)
	if err != nil {
		return nil, nil, err
	}
	if hasHeader {
		if header.ExchangeType != exchange {
			return nil, nil, wrap(ErrMalformed, "exchange type %d is not %d", header.ExchangeType, exchange)
		}
		payloads, err := ParsePayloadChain(data[isakmpHeaderLen:], header.NextPayload)
		if err != nil {
			return nil, nil, err
		}
		for i := range payloads {
			payloads[i].Offset += isakmpHeaderLen
		}
		return payloads, header, nil
	}
	first := fallbackFirst
	if len(data) >= payloadHeaderLen {
		// A bare chain cannot carry its own first payload type. SEQ is a
		// convenient and unambiguous marker for a push-only chain.
		length := int(binary.BigEndian.Uint16(data[2:4]))
		if exchange == ExchangeGroupKeyPush && length == 8 && len(data) >= 8 {
			first = PayloadSEQ
		} else if exchange == ExchangeGroupKeyPush && length == 4 {
			first = PayloadSA
		}
	}
	payloads, err := ParsePayloadChain(data, first)
	if err != nil {
		return nil, nil, err
	}
	return payloads, nil, nil
}

func lastPayloadIs(payloads []Payload, typ PayloadType) bool {
	return len(payloads) > 0 && payloads[len(payloads)-1].Type == typ
}

// NewSEQPayload builds a four-octet SEQ payload body.
func NewSEQPayload(seq uint32) Payload {
	body := make([]byte, 4)
	binary.BigEndian.PutUint32(body, seq)
	return Payload{Type: PayloadSEQ, Body: body}
}

// NewIDPayload builds a canonical GDOI ID payload. Identification data is
// encoded using the ISAKMP three-octet reserved layout.
func NewIDPayload(group GroupID) Payload {
	body := make([]byte, 4+len(group.Data))
	body[0] = group.Type
	copy(body[4:], group.Data)
	return Payload{Type: PayloadID, Body: body}
}

// NewHashPayload builds a HASH payload body.
func NewHashPayload(hash []byte) Payload {
	body := append([]byte(nil), hash...)
	return Payload{Type: PayloadHash, Body: body}
}

// NewSIGPayload builds an ECDSA-256 SIG payload body.
func NewSIGPayload(signature []byte) Payload {
	body := make([]byte, 4+len(signature))
	body[0] = SIGAlgECDSA256
	binary.BigEndian.PutUint16(body[2:4], uint16(len(signature)))
	copy(body[4:], signature)
	return Payload{Type: PayloadSIG, Body: body}
}
