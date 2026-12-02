// Package nbd implements an NBD (Network Block Device) protocol client.
package nbd

// Wire magic numbers (all multi-byte integers on the wire are big-endian).
const (
	HandshakeMagic       uint64 = 0x4e42444d41474943 // "NBDMAGIC"
	IHaveOptMagic        uint64 = 0x49484156454f5054 // "IHAVEOPT"
	OptionReplyMagic     uint64 = 0x0003e889045565a9
	RequestMagic         uint32 = 0x25609513
	SimpleReplyMagic     uint32 = 0x67446698
	StructuredReplyMagic uint32 = 0x668e33ef
)

// Server handshake flags.
const (
	HandshakeFlagFixedNewstyle uint16 = 1 << 0
	HandshakeFlagNoZeroes      uint16 = 1 << 1
)

// Client handshake flags.
const (
	ClientFlagFixedNewstyle uint32 = 1 << 0
	ClientFlagNoZeroes      uint32 = 1 << 1
)

// Option types sent during the option/negotiation phase.
const (
	OptAbort           uint32 = 2
	OptList            uint32 = 3
	OptGo              uint32 = 1
	OptInfo            uint32 = 6
	OptStructuredReply uint32 = 8
	OptSetMetaContext  uint32 = 9
)

// Option reply types.
const (
	RepAck            uint32 = 1
	RepServer         uint32 = 2
	RepInfo           uint32 = 3
	RepMetaContext    uint32 = 4
	RepErrBit         uint32 = 1 << 31
	RepErrUnsup       uint32 = RepErrBit | 1
	RepErrPolicy      uint32 = RepErrBit | 2
	RepErrInvalid     uint32 = RepErrBit | 3
	RepErrMetaUnknown uint32 = RepErrBit | 8
)

// Information descriptor types carried inside NBD_REP_INFO.
const (
	InfoExport      uint16 = 0
	InfoName        uint16 = 1
	InfoDescription uint16 = 2
	InfoBlockSize   uint16 = 3
)

// Transmission-phase command types.
const (
	CmdRead        uint16 = 0
	CmdWrite       uint16 = 1
	CmdDiscard     uint16 = 2
	CmdFlush       uint16 = 3
	CmdWriteZeroes uint16 = 6
	CmdBlockStatus uint16 = 7
)

// Command flags.
const (
	CmdFlagFUA    uint16 = 1 << 0
	CmdFlagNoHole uint16 = 1 << 1
	CmdFlagDF     uint16 = 1 << 2
	CmdFlagReqOne uint16 = 1 << 3
)

// Export transmission flags.
const (
	FlagHasFlags       uint16 = 1 << 0
	FlagReadOnly       uint16 = 1 << 1
	FlagSendFlush      uint16 = 1 << 2
	FlagSendFUA        uint16 = 1 << 3
	FlagRotational     uint16 = 1 << 4
	FlagSendTrim       uint16 = 1 << 5
	FlagSendWriteZeros uint16 = 1 << 6
	FlagSendDF         uint16 = 1 << 7
	FlagCanMultiConn   uint16 = 1 << 8
	FlagSendResize     uint16 = 1 << 9
	FlagSendCache      uint16 = 1 << 10
	FlagSendFastZero   uint16 = 1 << 11
)

// Structured reply chunk types.
const (
	ReplyTypeNone        uint16 = 0
	ReplyTypeOffsetData  uint16 = 1
	ReplyTypeOffsetHole  uint16 = 2
	ReplyTypeBlockStatus uint16 = 5
	ReplyTypeError       uint16 = (1 << 15) + 1
	ReplyTypeErrorOffset uint16 = (1 << 15) + 2
)

// Structured reply chunk flags.
const (
	ReplyFlagDone uint16 = 1 << 0
)

// base:allocation extent flags.
const (
	ExtentHole uint32 = 1
	ExtentZero uint32 = 2
)

// Well-known NBD error codes (subset of the Linux errno table).
const (
	ErrPermission uint32 = 1
	ErrIO         uint32 = 5
	ErrNoMem      uint32 = 12
	ErrInvalid    uint32 = 22
	ErrNoSpace    uint32 = 28
	ErrOverflow   uint32 = 75
	ErrNotSup     uint32 = 95
	ErrShutdown   uint32 = 108
)

// ProtocolError describes a malformed or spec-violating message.
type ProtocolError string

func (e ProtocolError) Error() string { return "nbd: protocol error: " + string(e) }

// Is lets errors.Is(err, ProtocolError("x")) match any protocol error.
func (e ProtocolError) Is(target error) bool {
	_, ok := target.(ProtocolError)
	return ok
}

// OptionError is returned when the server rejects a negotiation option.
type OptionError struct {
	Option  uint32
	Reply   uint32
	Code    uint32
	Message string
}

func (e *OptionError) Error() string {
	msg := e.Message
	if msg == "" {
		msg = "option rejected"
	}
	return "nbd: option error: " + msg
}

// ReplyError is the structured NBD_REPLY_TYPE_ERROR payload.
type ReplyError struct {
	Code    uint32
	Message string
}

func (e *ReplyError) Error() string {
	if e.Message != "" {
		return "nbd: reply error: " + e.Message
	}
	return "nbd: reply error"
}

// OffsetReplyError is the structured NBD_REPLY_TYPE_ERROR_OFFSET payload.
// Offset is the first byte not covered by successfully delivered fragments;
// every byte before it must already have been reassembled without gaps.
type OffsetReplyError struct {
	ReplyError
	Offset uint64
}

func (e *OffsetReplyError) Error() string {
	if e.Message != "" {
		return "nbd: offset reply error at " + uitoa(e.Offset) + ": " + e.Message
	}
	return "nbd: offset reply error at " + uitoa(e.Offset)
}

func uitoa(v uint64) string {
	if v == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for v > 0 {
		i--
		buf[i] = byte('0' + v%10)
		v /= 10
	}
	return string(buf[i:])
}
