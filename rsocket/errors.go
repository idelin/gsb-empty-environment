package rsocket

import "errors"

// Sentinel errors returned by the codec, reassembler and session state
// machine. Errors may be wrapped with fmt.Errorf("%w", ...).
var (
	ErrShortFrame       = errors.New("rsocket: frame shorter than required")
	ErrReservedBitSet   = errors.New("rsocket: reserved high bit of stream id is set")
	ErrUnknownFrameType = errors.New("rsocket: unknown or unsupported frame type")
	ErrZeroStreamID     = errors.New("rsocket: stream id 0 is reserved for connection level frames")
	ErrNonZeroStreamID  = errors.New("rsocket: connection level frames must use stream id 0")
	ErrIllegalStream    = errors.New("rsocket: stream id violates parity or monotonic ordering")
	ErrUnknownStream    = errors.New("rsocket: frame references an unknown or terminated stream")
	ErrZeroRequestN     = errors.New("rsocket: Request-N value must be greater than zero")
	ErrCreditOverflow   = errors.New("rsocket: Request-N credit would overflow int32")
	ErrNoCredit         = errors.New("rsocket: no Request-N credit available")
	ErrLeaseExpired     = errors.New("rsocket: lease is expired or has not been granted")
	ErrLeaseExhausted   = errors.New("rsocket: lease request budget exhausted")
	ErrLeaseNotEnabled  = errors.New("rsocket: lease mode is not enabled on this session")
	ErrMTUTooSmall      = errors.New("rsocket: mtu must be at least 64 bytes")
	ErrMetadataTooLarge = errors.New("rsocket: metadata exceeds 24 bit length limit")
	ErrReassembly       = errors.New("rsocket: invalid fragmented frame sequence")
	ErrBufferLimit      = errors.New("rsocket: per stream buffered payload limit exceeded")
	ErrSessionClosed    = errors.New("rsocket: session is closed")
)

// ErrorCode is the RSocket ERROR frame error code.
type ErrorCode uint32

// RSocket standard error codes.
const (
	ErrCodeInvalidSetup     ErrorCode = 0x00000001
	ErrCodeUnsupportedSetup ErrorCode = 0x00000002
	ErrCodeRejectedSetup    ErrorCode = 0x00000003
	ErrCodeRejectedResume   ErrorCode = 0x00000004
	ErrCodeConnectionError  ErrorCode = 0x00000101
	ErrCodeConnectionClose  ErrorCode = 0x00000102
	ErrCodeApplicationError ErrorCode = 0x00000201
	ErrCodeRejected         ErrorCode = 0x00000202
	ErrCodeCanceled         ErrorCode = 0x00000203
	ErrCodeInvalid          ErrorCode = 0x00000204
)

// RError is a decoded RSocket ERROR frame and also implements the error
// interface.
type RError struct {
	StreamID uint32
	Code     ErrorCode
	Message  string
}

func (e *RError) Error() string {
	return "rsocket: error frame stream=" + itoa(int64(e.StreamID)) +
		" code=0x" + hex32(uint32(e.Code)) + ": " + e.Message
}

func itoa(v int64) string {
	if v == 0 {
		return "0"
	}
	neg := v < 0
	if neg {
		v = -v
	}
	var buf [20]byte
	i := len(buf)
	for v > 0 {
		i--
		buf[i] = byte('0' + v%10)
		v /= 10
	}
	if neg {
		i--
		buf[i] = '-'
	}
	return string(buf[i:])
}

func hex32(v uint32) string {
	const digits = "0123456789abcdef"
	var buf [8]byte
	for i := len(buf) - 1; i >= 0; i-- {
		buf[i] = digits[v&0xf]
		v >>= 4
	}
	return string(buf[:])
}
