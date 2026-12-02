package nbd

import (
	"encoding/binary"
	"io"
)

var order = binary.BigEndian

// OptionRequest is a fixed-newstyle client option frame.
type OptionRequest struct {
	Type    uint32
	Payload []byte
}

// MarshalBinary encodes the 16-byte option header plus the payload.
func (o OptionRequest) MarshalBinary() ([]byte, error) {
	buf := make([]byte, 16+len(o.Payload))
	order.PutUint64(buf[0:8], IHaveOptMagic)
	order.PutUint32(buf[8:12], o.Type)
	order.PutUint32(buf[12:16], uint32(len(o.Payload)))
	copy(buf[16:], o.Payload)
	return buf, nil
}

// OptionReply is a server option reply frame.
type OptionReply struct {
	Type    uint32
	Payload []byte
}

// IsError reports whether the reply type carries the error bit.
func (r OptionReply) IsError() bool { return r.Type&RepErrBit != 0 }

// ReadOptionReply consumes one complete option reply from r.
func ReadOptionReply(r io.Reader) (OptionReply, error) {
	header := make([]byte, 16)
	if _, err := io.ReadFull(r, header); err != nil {
		return OptionReply{}, err
	}
	if order.Uint64(header[0:8]) != OptionReplyMagic {
		return OptionReply{}, ProtocolError("bad option reply magic")
	}
	typ := order.Uint32(header[8:12])
	length := order.Uint32(header[12:16])
	payload := make([]byte, length)
	if _, err := io.ReadFull(r, payload); err != nil {
		return OptionReply{}, err
	}
	return OptionReply{Type: typ, Payload: payload}, nil
}

// ExportInfo describes a single NBD_REP_INFO(INFO_EXPORT) descriptor and the
// optional block-size constraints discovered during negotiation.
type ExportInfo struct {
	Size          uint64
	Flags         uint16
	MinBlockSize  uint32
	PreferredSize uint32
	MaxBlockSize  uint32
}

// ReadOnly reports whether the export was advertised read-only.
func (e ExportInfo) ReadOnly() bool { return e.Flags&FlagReadOnly != 0 }

// ParseExportInfo decodes the payload of an INFO_EXPORT NBD_REP_INFO body.
func ParseExportInfo(payload []byte) (uint64, uint16, error) {
	if len(payload) != 10 {
		return 0, 0, ProtocolError("malformed INFO_EXPORT descriptor")
	}
	return order.Uint64(payload[0:8]), order.Uint16(payload[8:10]), nil
}

// ParseBlockSizeInfo decodes the 12-byte INFO_BLOCK_SIZE descriptor.
func ParseBlockSizeInfo(payload []byte) (min, preferred, max uint32, err error) {
	if len(payload) != 12 {
		return 0, 0, 0, ProtocolError("malformed INFO_BLOCK_SIZE descriptor")
	}
	return order.Uint32(payload[0:4]), order.Uint32(payload[4:8]), order.Uint32(payload[8:12]), nil
}

// MetaContext is one NBD_REP_META_CONTEXT advertisement.
type MetaContext struct {
	ID      uint32
	Context string
}

// MetaContextRequestPayload builds the payload of NBD_OPT_SET_META_CONTEXT:
// export name (no NUL), 32-bit query count, then length-prefixed queries.
func MetaContextRequestPayload(export string, queries []string) []byte {
	size := len(export) + 4
	for _, q := range queries {
		size += 4 + len(q)
	}
	buf := make([]byte, 0, size)
	buf = append(buf, []byte(export)...)
	tmp := make([]byte, 4)
	order.PutUint32(tmp, uint32(len(queries)))
	buf = append(buf, tmp...)
	for _, q := range queries {
		order.PutUint32(tmp, uint32(len(q)))
		buf = append(buf, tmp...)
		buf = append(buf, []byte(q)...)
	}
	return buf
}

// ParseMetaContext decodes one NBD_REP_META_CONTEXT payload.
func ParseMetaContext(payload []byte) (MetaContext, error) {
	if len(payload) < 8 {
		return MetaContext{}, ProtocolError("short NBD_REP_META_CONTEXT payload")
	}
	id := order.Uint32(payload[0:4])
	nameLen := order.Uint32(payload[4:8])
	if uint64(nameLen)+8 != uint64(len(payload)) {
		return MetaContext{}, ProtocolError("NBD_REP_META_CONTEXT length mismatch")
	}
	return MetaContext{ID: id, Context: string(payload[8:])}, nil
}

// GoPayload builds the NBD_OPT_GO payload: export name plus requested info
// descriptors (INFO_EXPORT and INFO_BLOCK_SIZE).
func GoPayload(export string, infoTypes ...uint16) []byte {
	buf := make([]byte, 0, len(export)+2+2*len(infoTypes))
	buf = append(buf, []byte(export)...)
	tmp := make([]byte, 2)
	order.PutUint16(tmp, uint16(len(infoTypes)))
	buf = append(buf, tmp...)
	for _, t := range infoTypes {
		order.PutUint16(tmp, t)
		buf = append(buf, tmp...)
	}
	return buf
}

// Request is a 28-byte transmission-phase command header.
type Request struct {
	Flags  uint16
	Type   uint16
	Cookie uint64
	Offset uint64
	Length uint32
}

// MarshalBinary encodes the request header (payload, if any, follows).
func (r Request) MarshalBinary() ([]byte, error) {
	buf := make([]byte, 28)
	order.PutUint32(buf[0:4], RequestMagic)
	order.PutUint16(buf[4:6], r.Flags)
	order.PutUint16(buf[6:8], r.Type)
	order.PutUint64(buf[8:16], r.Cookie)
	order.PutUint64(buf[16:24], r.Offset)
	order.PutUint32(buf[24:28], r.Length)
	return buf, nil
}

// SimpleReply is the 16-byte classic reply header.
type SimpleReply struct {
	Error  uint32
	Cookie uint64
}

// ReadSimpleReply consumes a simple reply header from r.
func ReadSimpleReply(r io.Reader) (SimpleReply, error) {
	buf := make([]byte, 16)
	if _, err := io.ReadFull(r, buf); err != nil {
		return SimpleReply{}, err
	}
	if order.Uint32(buf[0:4]) != SimpleReplyMagic {
		return SimpleReply{}, ProtocolError("bad simple reply magic")
	}
	return SimpleReply{
		Error:  order.Uint32(buf[4:8]),
		Cookie: order.Uint64(buf[8:16]),
	}, nil
}

// StructuredChunk is one structured reply chunk (payload already detached).
type StructuredChunk struct {
	Flags   uint16
	Type    uint16
	Cookie  uint64
	Length  uint32
	Payload []byte
}

// Done reports whether the NBD_REPLY_FLAG_DONE terminator bit is set.
func (c StructuredChunk) Done() bool { return c.Flags&ReplyFlagDone != 0 }

// IsError reports whether the chunk type carries the error bit.
func (c StructuredChunk) IsError() bool { return c.Type&(1<<15) != 0 }

// ReadStructuredChunk consumes one complete structured reply chunk.
func ReadStructuredChunk(r io.Reader) (StructuredChunk, error) {
	header := make([]byte, 20)
	if _, err := io.ReadFull(r, header); err != nil {
		return StructuredChunk{}, err
	}
	if order.Uint32(header[0:4]) != StructuredReplyMagic {
		return StructuredChunk{}, ProtocolError("bad structured reply magic")
	}
	chunk := StructuredChunk{
		Flags:  order.Uint16(header[4:6]),
		Type:   order.Uint16(header[6:8]),
		Cookie: order.Uint64(header[8:16]),
		Length: order.Uint32(header[16:20]),
	}
	chunk.Payload = make([]byte, chunk.Length)
	if _, err := io.ReadFull(r, chunk.Payload); err != nil {
		return StructuredChunk{}, err
	}
	return chunk, nil
}

// OffsetDataPayload is the body of NBD_REPLY_TYPE_OFFSET_DATA.
type OffsetDataPayload struct {
	Offset uint64
	Data   []byte
}

// ParseOffsetData decodes an OFFSET_DATA chunk payload.
func ParseOffsetData(payload []byte) (OffsetDataPayload, error) {
	if len(payload) < 8 {
		return OffsetDataPayload{}, ProtocolError("short OFFSET_DATA payload")
	}
	return OffsetDataPayload{
		Offset: order.Uint64(payload[0:8]),
		Data:   payload[8:],
	}, nil
}

// ParseOffsetHole decodes the 16-byte OFFSET_HOLE payload.
func ParseOffsetHole(payload []byte) (offset, length uint64, err error) {
	if len(payload) != 16 {
		return 0, 0, ProtocolError("malformed OFFSET_HOLE payload")
	}
	return order.Uint64(payload[0:8]), order.Uint64(payload[8:16]), nil
}

// ParseErrorPayload decodes an NBD_REPLY_TYPE_ERROR payload.
func ParseErrorPayload(payload []byte) (ReplyError, error) {
	if len(payload) < 6 {
		return ReplyError{}, ProtocolError("short ERROR payload")
	}
	code := order.Uint32(payload[0:4])
	msgLen := order.Uint16(payload[4:6])
	if uint64(msgLen)+6 != uint64(len(payload)) {
		return ReplyError{}, ProtocolError("ERROR payload length mismatch")
	}
	return ReplyError{Code: code, Message: string(payload[6:])}, nil
}

// ParseErrorOffsetPayload decodes an NBD_REPLY_TYPE_ERROR_OFFSET payload.
func ParseErrorOffsetPayload(payload []byte) (OffsetReplyError, error) {
	if len(payload) < 14 {
		return OffsetReplyError{}, ProtocolError("short ERROR_OFFSET payload")
	}
	base, err := ParseErrorPayload(payload[0 : len(payload)-8])
	if err != nil {
		return OffsetReplyError{}, err
	}
	return OffsetReplyError{
		ReplyError: base,
		Offset:     order.Uint64(payload[len(payload)-8:]),
	}, nil
}
