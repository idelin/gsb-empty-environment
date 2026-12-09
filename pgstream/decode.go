package pgstream

import "encoding/binary"

func (p *Parser) decodeStandard(h Header, payload []byte) (Event, error) {
	direction := p.effectiveDirection()
	if direction == DirectionAuto {
		direction = classifyDirection(h.Type, payload)
		if p.options.direction == DirectionAuto {
			p.detected = direction
		}
	}

	if h.Type == MsgDataRow && direction == DirectionServer {
		row, err := p.decodeDataRow(h, payload)
		if err != nil {
			return Event{}, err
		}
		return Event{Kind: EventRow, Offset: h.Offset, Type: h.Type, Direction: direction, Row: row}, nil
	}

	message := &Message{Header: h}
	event := Event{Kind: EventMessage, Offset: h.Offset, Type: h.Type, Direction: direction, Message: message}

	switch h.Type {
	case MsgQuery:
		reader := newCursor(payload, h.PayloadOffset)
		query, queryOffset, termOffset, err := reader.readCString("query string")
		if err != nil {
			return Event{}, err
		}
		if err := reader.requireEnd("Query"); err != nil {
			return Event{}, err
		}
		message.Query = &QueryMessage{Query: query, QueryOffset: queryOffset, TerminatorOffset: termOffset}
		if mode, ok := detectCopyQuery(query); ok {
			p.copyFSM.request(mode)
		}

	case MsgParse:
		parsed, err := decodeParse(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.Parse = parsed

	case MsgBind:
		bound, err := decodeBind(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.Bind = bound

	case MsgDescribe:
		// 'D' as a client message is Describe; server DataRow was handled above.
		described, err := decodeDescribe(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.Describe = described

	case MsgExecute:
		// This byte is also MsgErrorResponse.
		if direction == DirectionServer {
			notice, err := decodeErrorNotice(h, payload)
			if err != nil {
				return Event{}, err
			}
			message.ErrorNotice = notice
			p.copyFSM.errorResponse()
		} else {
			executed, err := decodeExecute(h, payload)
			if err != nil {
				return Event{}, err
			}
			message.Execute = executed
		}

	case MsgSync:
		if direction == DirectionServer {
			status, err := decodeParameterStatus(h, payload)
			if err != nil {
				return Event{}, err
			}
			message.ParameterStatus = status
		} else if len(payload) != 0 {
			return Event{}, protocolError(CodeInvalidMessage, ErrInvalidMessage, h.PayloadOffset,
				"Sync message must have an empty payload")
		}

	case MsgFlush:
		// This byte is also MsgCopyOutResponse.
		if direction == DirectionServer || len(payload) != 0 {
			response, err := decodeCopyResponse(h, payload, CopyModeOut)
			if err != nil {
				return Event{}, err
			}
			if err := p.copyFSM.begin(CopyModeOut, h.Offset); err != nil {
				return Event{}, err
			}
			message.CopyResponse = response
		} else {
			if len(payload) != 0 {
				return Event{}, protocolError(CodeInvalidMessage, ErrInvalidMessage, h.PayloadOffset,
					"Flush message must have an empty payload")
			}
		}

	case MsgTerminate:
		if len(payload) != 0 {
			return Event{}, protocolError(CodeInvalidMessage, ErrInvalidMessage, h.PayloadOffset,
				"Terminate message must have an empty payload")
		}
		p.copyFSM.reset()

	case MsgFunctionCall:
		call, err := decodeFunctionCall(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.FunctionCall = call

	case MsgPassword:
		reader := newCursor(payload, h.PayloadOffset)
		if _, _, _, err := reader.readCString("password or SASL response"); err != nil {
			return Event{}, err
		}
		if err := reader.requireEnd("PasswordMessage"); err != nil {
			return Event{}, err
		}

	case MsgRowDescription:
		description, err := decodeRowDescription(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.RowDescription = description

	case MsgCommandComplete:
		complete, err := decodeCommandComplete(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.CommandComplete = complete
		p.copyFSM.commandComplete()

	case MsgReadyForQuery:
		ready, err := decodeReady(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.Ready = ready
		p.copyFSM.reset()

	case MsgNoticeResponse:
		notice, err := decodeErrorNotice(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.ErrorNotice = notice

	case MsgBackendKeyData:
		keyData, err := decodeBackendKeyData(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.BackendKeyData = keyData

	case MsgAuthentication:
		auth, err := decodeAuthentication(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.Authentication = auth

	case MsgNotification:
		notification, err := decodeNotification(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.Notification = notification

	case MsgCopyInResponse:
		response, err := decodeCopyResponse(h, payload, CopyModeIn)
		if err != nil {
			return Event{}, err
		}
		if err := p.copyFSM.begin(CopyModeIn, h.Offset); err != nil {
			return Event{}, err
		}
		message.CopyResponse = response

	case MsgCopyBothResponse:
		response, err := decodeCopyResponse(h, payload, CopyModeBoth)
		if err != nil {
			return Event{}, err
		}
		if err := p.copyFSM.begin(CopyModeBoth, h.Offset); err != nil {
			return Event{}, err
		}
		message.CopyResponse = response

	case MsgCopyData:
		if err := p.copyFSM.data(h.Offset); err != nil {
			return Event{}, err
		}
		message.CopyData = &CopyDataMessage{Data: payload, DataOffset: h.PayloadOffset}

	case MsgCopyDone:
		if err := p.copyFSM.done(h.Offset); err != nil {
			return Event{}, err
		}
		if len(payload) != 0 {
			return Event{}, protocolError(CodeInvalidMessage, ErrInvalidMessage, h.PayloadOffset,
				"CopyDone message must have an empty payload")
		}

	case MsgCopyFail:
		if err := p.copyFSM.fail(h.Offset); err != nil {
			return Event{}, err
		}
		failed, err := decodeCopyFail(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.CopyFail = failed

	case MsgParameterDescription:
		description, err := decodeParameterDescription(h, payload)
		if err != nil {
			return Event{}, err
		}
		message.ParameterDescription = description

	case MsgParseComplete, MsgBindComplete, MsgCloseComplete, MsgNoData,
		MsgEmptyQueryResponse, MsgPortalSuspended:
		if len(payload) != 0 {
			return Event{}, protocolError(CodeInvalidMessage, ErrInvalidMessage, h.PayloadOffset,
				"message type %q must have an empty payload", h.Type)
		}

	case MsgFunctionCallResponse:
		// A successful FunctionCallResponse contains a variable-length result.
		message.Unknown = &UnknownMessage{Payload: append([]byte(nil), payload...)}

	case MsgNegotiateProtocolVersion:
		message.Unknown = &UnknownMessage{Payload: append([]byte(nil), payload...)}

	default:
		message.Unknown = &UnknownMessage{Payload: append([]byte(nil), payload...)}
	}

	return event, nil
}

func classifyDirection(t byte, payload []byte) Direction {
	switch t {
	case MsgQuery, MsgParse, MsgBind, MsgFunctionCall, MsgTerminate, MsgPassword:
		return DirectionClient
	case MsgAuthentication, MsgBackendKeyData, MsgRowDescription, MsgCommandComplete,
		MsgReadyForQuery, MsgNoticeResponse, MsgNotification,
		MsgCopyInResponse, MsgCopyBothResponse, MsgParseComplete, MsgBindComplete,
		MsgCloseComplete, MsgParameterDescription, MsgNoData, MsgEmptyQueryResponse,
		MsgPortalSuspended, MsgFunctionCallResponse, MsgNegotiateProtocolVersion:
		return DirectionServer
	case 'D': // MsgDataRow server / MsgDescribe client
		if looksLikeDataRow(payload) {
			return DirectionServer
		}
		return DirectionClient
	case 'E': // MsgErrorResponse server / MsgExecute client
		if looksLikeErrorNotice(payload) {
			return DirectionServer
		}
		return DirectionClient
	case 'S': // MsgParameterStatus server / MsgSync client
		if len(payload) == 0 {
			return DirectionClient
		}
		return DirectionServer
	case 'H': // MsgCopyOutResponse server / MsgFlush client
		if len(payload) == 0 {
			return DirectionClient
		}
		return DirectionServer
	case MsgCopyData, MsgCopyDone, MsgCopyFail:
		return DirectionAuto
	default:
		return DirectionAuto
	}
}

func looksLikeDataRow(payload []byte) bool {
	if len(payload) < 2 {
		return false
	}
	count := int(binary.BigEndian.Uint16(payload[:2]))
	if count < 0 || uint64(count)*4 > uint64(len(payload)-2) {
		return false
	}
	return true
}

func looksLikeErrorNotice(payload []byte) bool {
	if len(payload) == 0 || payload[len(payload)-1] != 0 {
		return false
	}
	pos := 0
	for pos < len(payload) {
		fieldType := payload[pos]
		pos++
		if fieldType == 0 {
			return pos == len(payload)
		}
		terminator := indexZero(payload[pos:])
		if terminator < 0 {
			return false
		}
		pos += terminator + 1
	}
	return false
}

func indexZero(b []byte) int {
	for i, v := range b {
		if v == 0 {
			return i
		}
	}
	return -1
}
