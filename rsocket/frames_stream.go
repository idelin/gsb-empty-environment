package rsocket

import "encoding/binary"

// RequestResponseFrame starts a Request-Response interaction.
type RequestResponseFrame struct {
	StreamID uint32
	Metadata []byte
	Data     []byte
}

func (f *RequestResponseFrame) frameType() FrameType { return TypeRequestResponse }
func (f *RequestResponseFrame) streamID() uint32     { return f.StreamID }
func (f *RequestResponseFrame) flags() uint16        { return payloadFlag(f.Metadata) }

func (f *RequestResponseFrame) encode(dst []byte) []byte {
	dst = Header{StreamID: f.StreamID, Type: TypeRequestResponse, Flags: f.flags()}.encode(dst)
	return encodePayloadBody(dst, f.Metadata, f.Data)
}

func decodeRequestResponse(h Header, c *cursor) (Frame, Header, error) {
	if h.StreamID == 0 {
		return nil, h, ErrZeroStreamID
	}
	f := &RequestResponseFrame{StreamID: h.StreamID}
	meta, data, err := c.payload(h.HasMetadata())
	if err != nil {
		return nil, h, err
	}
	f.Metadata, f.Data = meta, data
	return f, h, c.remain()
}

// RequestStreamFrame starts a Request-Stream interaction carrying the initial
// Request-N credit.
type RequestStreamFrame struct {
	StreamID uint32
	InitialN uint32
	Metadata []byte
	Data     []byte
}

func (f *RequestStreamFrame) frameType() FrameType { return TypeRequestStream }
func (f *RequestStreamFrame) streamID() uint32     { return f.StreamID }
func (f *RequestStreamFrame) flags() uint16        { return payloadFlag(f.Metadata) }

func (f *RequestStreamFrame) encode(dst []byte) []byte {
	dst = Header{StreamID: f.StreamID, Type: TypeRequestStream, Flags: f.flags()}.encode(dst)
	dst = binary.BigEndian.AppendUint32(dst, f.InitialN)
	return encodePayloadBody(dst, f.Metadata, f.Data)
}

func decodeRequestStream(h Header, c *cursor) (Frame, Header, error) {
	if h.StreamID == 0 {
		return nil, h, ErrZeroStreamID
	}
	f := &RequestStreamFrame{StreamID: h.StreamID}
	n, err := c.u32()
	if err != nil {
		return nil, h, err
	}
	f.InitialN = n
	meta, data, err := c.payload(h.HasMetadata())
	if err != nil {
		return nil, h, err
	}
	f.Metadata, f.Data = meta, data
	return f, h, c.remain()
}

// RequestChannelFrame starts a bidirectional Request-Channel interaction.
type RequestChannelFrame struct {
	StreamID uint32
	InitialN uint32
	Complete bool
	Metadata []byte
	Data     []byte
}

func (f *RequestChannelFrame) frameType() FrameType { return TypeRequestChannel }
func (f *RequestChannelFrame) streamID() uint32     { return f.StreamID }
func (f *RequestChannelFrame) flags() uint16 {
	fl := payloadFlag(f.Metadata)
	if f.Complete {
		fl |= FlagComplete
	}
	return fl
}

func (f *RequestChannelFrame) encode(dst []byte) []byte {
	dst = Header{StreamID: f.StreamID, Type: TypeRequestChannel, Flags: f.flags()}.encode(dst)
	dst = binary.BigEndian.AppendUint32(dst, f.InitialN)
	return encodePayloadBody(dst, f.Metadata, f.Data)
}

func decodeRequestChannel(h Header, c *cursor) (Frame, Header, error) {
	if h.StreamID == 0 {
		return nil, h, ErrZeroStreamID
	}
	f := &RequestChannelFrame{
		StreamID: h.StreamID,
		Complete: h.Flags&FlagComplete != 0,
	}
	n, err := c.u32()
	if err != nil {
		return nil, h, err
	}
	f.InitialN = n
	meta, data, err := c.payload(h.HasMetadata())
	if err != nil {
		return nil, h, err
	}
	f.Metadata, f.Data = meta, data
	return f, h, c.remain()
}

// RequestNFrame grants additional Request-N credit on a stream.
type RequestNFrame struct {
	StreamID uint32
	N        uint32
}

func (f *RequestNFrame) frameType() FrameType { return TypeRequestN }
func (f *RequestNFrame) streamID() uint32     { return f.StreamID }
func (f *RequestNFrame) flags() uint16        { return 0 }

func (f *RequestNFrame) encode(dst []byte) []byte {
	dst = Header{StreamID: f.StreamID, Type: TypeRequestN}.encode(dst)
	return binary.BigEndian.AppendUint32(dst, f.N)
}

func decodeRequestN(h Header, c *cursor) (Frame, Header, error) {
	if h.StreamID == 0 {
		return nil, h, ErrZeroStreamID
	}
	f := &RequestNFrame{StreamID: h.StreamID}
	n, err := c.u32()
	if err != nil {
		return nil, h, err
	}
	f.N = n
	return f, h, c.remain()
}

// CancelFrame cancels a stream.
type CancelFrame struct {
	StreamID uint32
}

func (f *CancelFrame) frameType() FrameType { return TypeCancel }
func (f *CancelFrame) streamID() uint32     { return f.StreamID }
func (f *CancelFrame) flags() uint16        { return 0 }

func (f *CancelFrame) encode(dst []byte) []byte {
	return Header{StreamID: f.StreamID, Type: TypeCancel}.encode(dst)
}

// PayloadFrame carries stream data, metadata and/or the COMPLETE terminal.
type PayloadFrame struct {
	StreamID uint32
	Complete bool
	Metadata []byte
	Data     []byte
}

func (f *PayloadFrame) frameType() FrameType { return TypePayload }
func (f *PayloadFrame) streamID() uint32     { return f.StreamID }
func (f *PayloadFrame) flags() uint16 {
	fl := payloadFlag(f.Metadata)
	if f.Complete {
		fl |= FlagComplete
	}
	return fl
}

func (f *PayloadFrame) encode(dst []byte) []byte {
	dst = Header{StreamID: f.StreamID, Type: TypePayload, Flags: f.flags()}.encode(dst)
	return encodePayloadBody(dst, f.Metadata, f.Data)
}

func decodePayload(h Header, c *cursor) (Frame, Header, error) {
	if h.StreamID == 0 {
		return nil, h, ErrZeroStreamID
	}
	f := &PayloadFrame{
		StreamID: h.StreamID,
		Complete: h.Flags&FlagComplete != 0,
	}
	meta, data, err := c.payload(h.HasMetadata())
	if err != nil {
		return nil, h, err
	}
	f.Metadata, f.Data = meta, data
	return f, h, c.remain()
}

// ErrorFrame is an RSocket ERROR frame and implements the error interface.
type ErrorFrame struct {
	StreamID uint32
	Code     ErrorCode
	Message  string
}

func (f *ErrorFrame) frameType() FrameType { return TypeError }
func (f *ErrorFrame) streamID() uint32     { return f.StreamID }
func (f *ErrorFrame) flags() uint16        { return 0 }

func (f *ErrorFrame) encode(dst []byte) []byte {
	dst = Header{StreamID: f.StreamID, Type: TypeError}.encode(dst)
	dst = binary.BigEndian.AppendUint32(dst, uint32(f.Code))
	return append(dst, f.Message...)
}

func decodeError(h Header, c *cursor) (Frame, Header, error) {
	code, err := c.u32()
	if err != nil {
		return nil, h, err
	}
	f := &ErrorFrame{
		StreamID: h.StreamID,
		Code:     ErrorCode(code),
		Message:  string(c.rest()),
	}
	return f, h, nil
}

// Error returns a human readable representation and implements error.
func (f *ErrorFrame) Error() string {
	return (&RError{StreamID: f.StreamID, Code: f.Code, Message: f.Message}).Error()
}
