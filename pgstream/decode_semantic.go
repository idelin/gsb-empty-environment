package pgstream

import "encoding/binary"

func decodeParse(h Header, payload []byte) (*ParseMessage, error) {
	c := newCursor(payload, h.PayloadOffset)
	name, nameOffset, _, err := c.readCString("Parse prepared statement name")
	if err != nil {
		return nil, err
	}
	query, queryOffset, _, err := c.readCString("Parse query")
	if err != nil {
		return nil, err
	}
	parameterCount, _, err := c.readUint16("Parse parameter OID count")
	if err != nil {
		return nil, err
	}
	oids := make([]uint32, int(parameterCount))
	for i := range oids {
		oids[i], _, err = c.readUint32("Parse parameter OID")
		if err != nil {
			return nil, err
		}
	}
	if err := c.requireEnd("Parse"); err != nil {
		return nil, err
	}
	return &ParseMessage{
		Name:           name,
		NameOffset:     nameOffset,
		Query:          query,
		QueryOffset:    queryOffset,
		ParameterCount: int(parameterCount),
		ParameterOIDs:  oids,
	}, nil
}

func readInt16Array(c *cursor, what string) ([]int16, error) {
	count, _, err := c.readUint16(what + " count")
	if err != nil {
		return nil, err
	}
	values := make([]int16, int(count))
	for i := range values {
		values[i], _, err = c.readInt16(what)
		if err != nil {
			return nil, err
		}
	}
	return values, nil
}

func decodeBind(h Header, payload []byte) (*BindMessage, error) {
	c := newCursor(payload, h.PayloadOffset)
	portalName, portalOffset, _, err := c.readCString("Bind portal name")
	if err != nil {
		return nil, err
	}
	statementName, statementOffset, _, err := c.readCString("Bind statement name")
	if err != nil {
		return nil, err
	}
	parameterFormats, err := readInt16Array(c, "Bind parameter format code")
	if err != nil {
		return nil, err
	}
	parameterCount, _, err := c.readUint16("Bind parameter count")
	if err != nil {
		return nil, err
	}
	parameters := make([]BindParameter, int(parameterCount))
	for i := range parameters {
		length, lengthOffset, err := c.readInt32("Bind parameter length")
		if err != nil {
			return nil, err
		}
		parameter := BindParameter{Index: i, Length: length, LengthOffset: lengthOffset}
		if length < -1 {
			return nil, protocolError(CodeInvalidLength, ErrInvalidLength, lengthOffset,
				"Bind parameter length %d is neither -1 (NULL) nor non-negative", length)
		}
		if length == -1 {
			parameter.Null = true
		} else {
			if int64(length) > int64(c.remaining()) {
				return nil, protocolError(CodeInvalidLength, ErrInvalidLength, lengthOffset,
					"Bind parameter length %d exceeds %d remaining payload bytes", length, c.remaining())
			}
			value, valueOffset, err := c.take(int(length), "Bind parameter value")
			if err != nil {
				return nil, err
			}
			parameter.Value = value
			parameter.ValueOffset = valueOffset
		}
		parameters[i] = parameter
	}
	resultFormats, err := readInt16Array(c, "Bind result format code")
	if err != nil {
		return nil, err
	}
	if err := c.requireEnd("Bind"); err != nil {
		return nil, err
	}
	return &BindMessage{
		PortalName:       portalName,
		PortalOffset:     portalOffset,
		StatementName:    statementName,
		StatementOffset:  statementOffset,
		ParameterFormats: parameterFormats,
		Parameters:       parameters,
		ResultFormats:    resultFormats,
	}, nil
}

func decodeDescribe(h Header, payload []byte) (*DescribeMessage, error) {
	c := newCursor(payload, h.PayloadOffset)
	objectType, objectTypeOffset, err := c.readByte("Describe object type")
	if err != nil {
		return nil, err
	}
	if objectType != 'S' && objectType != 'P' {
		return nil, protocolError(CodeInvalidMessage, ErrInvalidMessage, objectTypeOffset,
			"Describe object type must be 'S' or 'P', got %q", objectType)
	}
	name, nameOffset, _, err := c.readCString("Describe object name")
	if err != nil {
		return nil, err
	}
	if err := c.requireEnd("Describe"); err != nil {
		return nil, err
	}
	return &DescribeMessage{
		ObjectType:       objectType,
		ObjectTypeOffset: objectTypeOffset,
		Name:             name,
		NameOffset:       nameOffset,
	}, nil
}

func decodeExecute(h Header, payload []byte) (*ExecuteMessage, error) {
	c := newCursor(payload, h.PayloadOffset)
	portalName, portalOffset, _, err := c.readCString("Execute portal name")
	if err != nil {
		return nil, err
	}
	maxRows, maxRowsOffset, err := c.readUint32("Execute maximum row count")
	if err != nil {
		return nil, err
	}
	if err := c.requireEnd("Execute"); err != nil {
		return nil, err
	}
	return &ExecuteMessage{
		PortalName:    portalName,
		PortalOffset:  portalOffset,
		MaxRows:       maxRows,
		MaxRowsOffset: maxRowsOffset,
	}, nil
}

func decodeFunctionCall(h Header, payload []byte) (*FunctionCallMessage, error) {
	c := newCursor(payload, h.PayloadOffset)
	functionID, functionIDOffset, err := c.readUint32("FunctionCall function OID")
	if err != nil {
		return nil, err
	}
	argumentFormats, err := readInt16Array(c, "FunctionCall argument format code")
	if err != nil {
		return nil, err
	}
	argumentCount, _, err := c.readUint16("FunctionCall argument count")
	if err != nil {
		return nil, err
	}
	arguments := make([]BindParameter, int(argumentCount))
	for i := range arguments {
		length, lengthOffset, err := c.readInt32("FunctionCall argument length")
		if err != nil {
			return nil, err
		}
		argument := BindParameter{Index: i, Length: length, LengthOffset: lengthOffset}
		if length < -1 {
			return nil, protocolError(CodeInvalidLength, ErrInvalidLength, lengthOffset,
				"FunctionCall argument length %d is invalid", length)
		}
		if length == -1 {
			argument.Null = true
		} else {
			value, valueOffset, err := c.take(int(length), "FunctionCall argument value")
			if err != nil {
				return nil, err
			}
			argument.Value = value
			argument.ValueOffset = valueOffset
		}
		arguments[i] = argument
	}
	resultFormat, resultFormatOffset, err := c.readInt16("FunctionCall result format")
	if err != nil {
		return nil, err
	}
	if err := c.requireEnd("FunctionCall"); err != nil {
		return nil, err
	}
	return &FunctionCallMessage{
		FunctionID:         functionID,
		FunctionIDOffset:   functionIDOffset,
		ArgumentFormats:    argumentFormats,
		Arguments:          arguments,
		ResultFormat:       resultFormat,
		ResultFormatOffset: resultFormatOffset,
	}, nil
}

func decodeParameterStatus(h Header, payload []byte) (*ParameterStatus, error) {
	c := newCursor(payload, h.PayloadOffset)
	name, nameOffset, _, err := c.readCString("ParameterStatus name")
	if err != nil {
		return nil, err
	}
	value, valueOffset, _, err := c.readCString("ParameterStatus value")
	if err != nil {
		return nil, err
	}
	if err := c.requireEnd("ParameterStatus"); err != nil {
		return nil, err
	}
	return &ParameterStatus{Name: name, Value: value, NameOffset: nameOffset, ValueOffset: valueOffset}, nil
}

func decodeBackendKeyData(h Header, payload []byte) (*BackendKeyData, error) {
	c := newCursor(payload, h.PayloadOffset)
	pid, pidOffset, err := c.readUint32("BackendKeyData PID")
	if err != nil {
		return nil, err
	}
	secretKey, secretOffset, err := c.readUint32("BackendKeyData secret key")
	if err != nil {
		return nil, err
	}
	if err := c.requireEnd("BackendKeyData"); err != nil {
		return nil, err
	}
	return &BackendKeyData{PID: pid, SecretKey: secretKey, PIDOffset: pidOffset, SecretOffset: secretOffset}, nil
}

// minColumnDescriptionSize is name NUL (1) plus the fixed 18 bytes following
// the name in RowDescription.
const minColumnDescriptionSize = 19

func decodeRowDescription(h Header, payload []byte) (*RowDescription, error) {
	if len(payload) < 2 {
		return nil, protocolError(CodeTruncated, ErrTruncated, h.PayloadOffset,
			"RowDescription is missing column count")
	}
	countOffset := h.PayloadOffset
	rawCount := binary.BigEndian.Uint16(payload[:2])
	count := int(int16(rawCount))
	if count < 0 {
		return nil, protocolError(CodeColumnCount, ErrColumnCount, countOffset,
			"RowDescription column count %d is negative when decoded as Int16", rawCount)
	}
	maxPossible := (len(payload) - 2) / minColumnDescriptionSize
	if count > maxPossible {
		return nil, protocolError(CodeColumnCount, ErrColumnCount, countOffset,
			"RowDescription column count %d cannot fit in %d payload byte(s); at most %d column(s) are possible",
			count, len(payload), maxPossible)
	}

	c := newCursor(payload, h.PayloadOffset)
	if _, _, err := c.readUint16("RowDescription column count"); err != nil {
		return nil, err
	}
	columns := make([]ColumnDescription, 0, count)
	for i := 0; i < count; i++ {
		name, nameOffset, _, err := c.readCString("RowDescription column name")
		if err != nil {
			return nil, err
		}
		tableOID, tableOffset, err := c.readUint32("RowDescription table OID")
		if err != nil {
			return nil, err
		}
		attribute, attributeOffset, err := c.readInt16("RowDescription column attribute")
		if err != nil {
			return nil, err
		}
		dataTypeOID, dataTypeOffset, err := c.readUint32("RowDescription data type OID")
		if err != nil {
			return nil, err
		}
		typeSize, typeSizeOffset, err := c.readInt16("RowDescription type size")
		if err != nil {
			return nil, err
		}
		typeModifier, typeModifierOffset, err := c.readInt32("RowDescription type modifier")
		if err != nil {
			return nil, err
		}
		format, formatOffset, err := c.readInt16("RowDescription format")
		if err != nil {
			return nil, err
		}
		columns = append(columns, ColumnDescription{
			Name:            name,
			NameOffset:      nameOffset,
			TableOID:        tableOID,
			TableOIDOffset:  tableOffset,
			Attribute:       attribute,
			AttributeOffset: attributeOffset,
			DataTypeOID:     dataTypeOID,
			DataTypeOffset:  dataTypeOffset,
			TypeSize:        typeSize,
			TypeSizeOffset:  typeSizeOffset,
			TypeModifier:    typeModifier,
			TypeModOffset:   typeModifierOffset,
			Format:          format,
			FormatOffset:    formatOffset,
		})
	}
	if err := c.requireEnd("RowDescription"); err != nil {
		return nil, err
	}
	return &RowDescription{Columns: columns}, nil
}

func (p *Parser) decodeDataRow(h Header, payload []byte) (Row, error) {
	if len(payload) < 2 {
		return Row{}, protocolError(CodeTruncated, ErrTruncated, h.PayloadOffset,
			"DataRow is missing column count")
	}
	countOffset := h.PayloadOffset
	rawCount := binary.BigEndian.Uint16(payload[:2])
	count := int(int16(rawCount))
	if count < 0 {
		return Row{}, protocolError(CodeColumnCount, ErrColumnCount, countOffset,
			"DataRow column count %d is negative when decoded as Int16", rawCount)
	}
	if uint64(count)*4 > uint64(len(payload)-2) {
		return Row{}, protocolError(CodeColumnCount, ErrColumnCount, countOffset,
			"DataRow column count %d requires at least %d length-prefix bytes but payload has %d after count",
			count, count*4, len(payload)-2)
	}

	row := Row{
		Type:          h.Type,
		Offset:        h.Offset,
		LengthOffset:  h.LengthOffset,
		PayloadOffset: h.PayloadOffset,
		Length:        h.Length,
		ColumnCount:   count,
		Columns:       p.rowColumns[:0],
	}
	if cap(row.Columns) < count {
		row.Columns = make([]Column, 0, count)
	}
	c := cursor{data: payload, base: h.PayloadOffset}
	if _, _, err := c.readUint16("DataRow column count"); err != nil {
		return Row{}, err
	}
	for i := 0; i < count; i++ {
		length, lengthOffset, err := c.readInt32("DataRow field length")
		if err != nil {
			return Row{}, err
		}
		column := Column{Index: i, Length: length, LengthOffset: lengthOffset}
		switch {
		case length < -1:
			return Row{}, protocolError(CodeInvalidLength, ErrInvalidLength, lengthOffset,
				"DataRow field length %d is neither -1 (NULL) nor non-negative", length)
		case length == -1:
			column.Null = true
		default:
			if int64(length) > int64(c.remaining()) {
				return Row{}, protocolError(CodeInvalidLength, ErrInvalidLength, lengthOffset,
					"DataRow field length %d exceeds %d remaining payload bytes", length, c.remaining())
			}
			value, valueOffset, err := c.take(int(length), "DataRow field value")
			if err != nil {
				return Row{}, err
			}
			column.Value = value
			column.ValueOffset = valueOffset
		}
		row.Columns = append(row.Columns, column)
	}
	if err := c.requireEnd("DataRow"); err != nil {
		return Row{}, err
	}
	p.rowColumns = row.Columns
	return row, nil
}

func decodeCommandComplete(h Header, payload []byte) (*CommandComplete, error) {
	c := newCursor(payload, h.PayloadOffset)
	tag, tagOffset, terminatorOffset, err := c.readCString("CommandComplete command tag")
	if err != nil {
		return nil, err
	}
	if err := c.requireEnd("CommandComplete"); err != nil {
		return nil, err
	}
	return &CommandComplete{CommandTag: tag, TagOffset: tagOffset, TerminatorOffset: terminatorOffset}, nil
}

func decodeReady(h Header, payload []byte) (*ReadyForQuery, error) {
	c := newCursor(payload, h.PayloadOffset)
	status, statusOffset, err := c.readByte("ReadyForQuery transaction status")
	if err != nil {
		return nil, err
	}
	if status != 'I' && status != 'T' && status != 'E' {
		return nil, protocolError(CodeInvalidMessage, ErrInvalidMessage, statusOffset,
			"ReadyForQuery status must be 'I', 'T', or 'E', got %q", status)
	}
	if err := c.requireEnd("ReadyForQuery"); err != nil {
		return nil, err
	}
	return &ReadyForQuery{Status: status, StatusOffset: statusOffset}, nil
}

func decodeErrorNotice(h Header, payload []byte) (*ErrorNotice, error) {
	c := newCursor(payload, h.PayloadOffset)
	notice := &ErrorNotice{}
	for {
		fieldType, typeOffset, err := c.readByte("ErrorResponse field type")
		if err != nil {
			return nil, err
		}
		if fieldType == 0 {
			notice.TerminatorOffset = typeOffset
			break
		}
		value, valueOffset, _, err := c.readCString("ErrorResponse field value")
		if err != nil {
			return nil, err
		}
		notice.Fields = append(notice.Fields, ErrorField{
			Type:        fieldType,
			TypeOffset:  typeOffset,
			Value:       value,
			ValueOffset: valueOffset,
		})
	}
	if err := c.requireEnd("ErrorResponse"); err != nil {
		return nil, err
	}
	return notice, nil
}

func decodeNotification(h Header, payload []byte) (*NotificationResponse, error) {
	c := newCursor(payload, h.PayloadOffset)
	pid, pidOffset, err := c.readUint32("NotificationResponse PID")
	if err != nil {
		return nil, err
	}
	channel, channelOffset, _, err := c.readCString("NotificationResponse channel")
	if err != nil {
		return nil, err
	}
	payloadValue, payloadOffset, _, err := c.readCString("NotificationResponse payload")
	if err != nil {
		return nil, err
	}
	if err := c.requireEnd("NotificationResponse"); err != nil {
		return nil, err
	}
	return &NotificationResponse{
		PID: pid, PIDOffset: pidOffset,
		Channel: channel, ChannelOffset: channelOffset,
		Payload: payloadValue, PayloadOffset: payloadOffset,
	}, nil
}

func decodeAuthentication(h Header, payload []byte) (*Authentication, error) {
	c := newCursor(payload, h.PayloadOffset)
	authType, authTypeOffset, err := c.readUint32("Authentication type")
	if err != nil {
		return nil, err
	}
	auth := &Authentication{AuthType: authType, AuthTypeOffset: authTypeOffset}
	if authType == 10 { // AuthenticationSASL
		for c.remaining() > 0 {
			mechanism, _, _, err := c.readCString("SASL mechanism")
			if err != nil {
				return nil, err
			}
			auth.Mechanisms = append(auth.Mechanisms, mechanism)
		}
	} else {
		data, _, err := c.take(c.remaining(), "Authentication data")
		if err != nil {
			return nil, err
		}
		auth.Data = data
	}
	return auth, nil
}

func decodeCopyResponse(h Header, payload []byte, mode CopyMode) (*CopyResponse, error) {
	c := newCursor(payload, h.PayloadOffset)
	format, formatOffset, err := c.readByte("Copy response format")
	if err != nil {
		return nil, err
	}
	countRaw, countOffset, err := c.readUint16("Copy response column count")
	if err != nil {
		return nil, err
	}
	count := int(int16(countRaw))
	if count < 0 {
		return nil, protocolError(CodeColumnCount, ErrColumnCount, countOffset,
			"Copy response column count %d is negative", countRaw)
	}
	if count > c.remaining()/2 {
		return nil, protocolError(CodeColumnCount, ErrColumnCount, countOffset,
			"Copy response column count %d exceeds %d available format byte(s)", count, c.remaining())
	}
	formats := make([]int16, count)
	for i := range formats {
		formats[i], _, err = c.readInt16("Copy response column format")
		if err != nil {
			return nil, err
		}
	}
	if err := c.requireEnd("Copy response"); err != nil {
		return nil, err
	}
	return &CopyResponse{Format: format, FormatOffset: formatOffset, ColumnCount: count, ColumnFormats: formats}, nil
}

func decodeCopyFail(h Header, payload []byte) (*CopyFailMessage, error) {
	c := newCursor(payload, h.PayloadOffset)
	message, messageOffset, terminatorOffset, err := c.readCString("CopyFail message")
	if err != nil {
		return nil, err
	}
	if err := c.requireEnd("CopyFail"); err != nil {
		return nil, err
	}
	return &CopyFailMessage{Message: message, MessageOffset: messageOffset, TerminatorOffset: terminatorOffset}, nil
}

func decodeParameterDescription(h Header, payload []byte) (*ParameterDescription, error) {
	c := newCursor(payload, h.PayloadOffset)
	count, _, err := c.readUint16("ParameterDescription count")
	if err != nil {
		return nil, err
	}
	oids := make([]uint32, int(count))
	for i := range oids {
		oids[i], _, err = c.readUint32("ParameterDescription data type OID")
		if err != nil {
			return nil, err
		}
	}
	if err := c.requireEnd("ParameterDescription"); err != nil {
		return nil, err
	}
	return &ParameterDescription{ParameterOIDs: oids}, nil
}
