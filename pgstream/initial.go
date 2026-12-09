package pgstream

import "encoding/binary"

func (p *Parser) decodeInitial(data []byte) (Event, error) {
	offset := p.offset
	declaredLength := binary.BigEndian.Uint32(data[0:4])
	code := binary.BigEndian.Uint32(data[4:8])
	packet := &InitialPacket{
		Offset:       offset,
		LengthOffset: offset,
		Length:       declaredLength,
		Code:         code,
	}
	event := Event{Kind: EventInitial, Offset: offset, Direction: DirectionClient, Initial: packet}

	switch code {
	case ProtocolVersion30:
		packet.Kind = InitialStartup
		packet.ProtocolVersion = code
		reader := newCursor(data[8:], offset+8)
		for {
			if reader.remaining() == 0 {
				return Event{}, protocolError(CodeMissingTerminator, ErrMissingTerminator,
					offset+int64(len(data)), "startup parameters are missing their terminating NUL")
			}
			if reader.data[reader.pos] == 0 {
				reader.pos++
				break
			}
			key, keyOffset, _, err := reader.readCString("startup parameter key")
			if err != nil {
				return Event{}, err
			}
			value, valueOffset, _, err := reader.readCString("startup parameter value")
			if err != nil {
				return Event{}, err
			}
			packet.Parameters = append(packet.Parameters, KeyValue{
				Key:         key,
				Value:       value,
				KeyOffset:   keyOffset,
				ValueOffset: valueOffset,
			})
		}
		if err := reader.requireEnd("startup parameters"); err != nil {
			return Event{}, err
		}
		return event, nil

	case SSLRequestCode:
		if declaredLength != 8 {
			return Event{}, protocolError(CodeInvalidLength, ErrInvalidLength, offset,
				"SSLRequest length must be 8, got %d", declaredLength)
		}
		packet.Kind = InitialSSL
		return event, nil

	case GSSENCRequestCode:
		if declaredLength != 8 {
			return Event{}, protocolError(CodeInvalidLength, ErrInvalidLength, offset,
				"GSSENCRequest length must be 8, got %d", declaredLength)
		}
		packet.Kind = InitialGSS
		return event, nil

	case CancelRequestCode:
		if declaredLength != 16 {
			return Event{}, protocolError(CodeInvalidLength, ErrInvalidLength, offset,
				"CancelRequest length must be 16, got %d", declaredLength)
		}
		packet.Kind = InitialCancel
		packet.PID = binary.BigEndian.Uint32(data[8:12])
		packet.SecretKey = binary.BigEndian.Uint32(data[12:16])
		return event, nil

	default:
		return Event{}, protocolError(CodeUnknownProtocol, ErrUnknownProtocol, offset+4,
			"unrecognized initial protocol code 0x%08x (expected protocol 3.0 0x%08x, SSL 0x%08x, or cancel 0x%08x)",
			code, ProtocolVersion30, SSLRequestCode, CancelRequestCode)
	}
}
