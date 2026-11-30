package qpack

import "errors"

// Protocol errors use the names assigned by RFC 9204. Callers should treat
// these errors as fatal for the QPACK connection unless explicitly noted.
var (
	ErrNeedMoreData          = errors.New("qpack: need more data")
	ErrIntegerOverflow       = errors.New("qpack: integer overflow")
	ErrInvalidPrefix         = errors.New("qpack: invalid prefix length")
	ErrInvalidHuffman        = errors.New("qpack: invalid Huffman encoding")
	ErrDecompressionFailed   = errors.New("qpack: QPACK_DECOMPRESSION_FAILED")
	ErrEncoderStreamError    = errors.New("qpack: QPACK_ENCODER_STREAM_ERROR")
	ErrDecoderStreamError    = errors.New("qpack: QPACK_DECODER_STREAM_ERROR")
	ErrBlocked               = errors.New("qpack: field section is blocked")
	ErrEvictionBlocked       = errors.New("qpack: dynamic table entry is referenced by an unacknowledged stream")
	ErrEntryTooLarge         = errors.New("qpack: entry exceeds dynamic table capacity")
	ErrInvalidIndex          = errors.New("qpack: invalid table index")
	ErrTableCapacity         = errors.New("qpack: invalid dynamic table capacity")
	ErrStreamAlreadyOpen     = errors.New("qpack: stream already has an unacknowledged field section")
	ErrUnknownStream         = errors.New("qpack: no unacknowledged field section for stream")
	ErrFatal                 = errors.New("qpack: state machine is in a failed state")
	ErrHeaderSectionTooLarge = errors.New("qpack: field section exceeds configured limit")
	ErrTooManyFields         = errors.New("qpack: field section contains too many fields")
)

// RFC spellings are provided as aliases for hosts that map wire error codes
// directly to exported sentinels.
var (
	ErrQPACKDecompressionFailed = ErrDecompressionFailed
	ErrQPACKEncoderStreamError  = ErrEncoderStreamError
	ErrQPACKDecoderStreamError  = ErrDecoderStreamError
)

const (
	ErrorCodeDecompressionFailed = "QPACK_DECOMPRESSION_FAILED"
	ErrorCodeEncoderStreamError  = "QPACK_ENCODER_STREAM_ERROR"
	ErrorCodeDecoderStreamError  = "QPACK_DECODER_STREAM_ERROR"
)

// BlockedError is returned when a field section requires inserts that have not
// arrived yet. It wraps ErrBlocked.
type BlockedError struct {
	StreamID            uint64
	RequiredInsertCount uint64
	InsertCount         uint64
}

func (e *BlockedError) Error() string {
	return "qpack: field section blocked (stream=" + u64(e.StreamID) +
		" required_insert_count=" + u64(e.RequiredInsertCount) +
		" insert_count=" + u64(e.InsertCount) + ")"
}

func (e *BlockedError) Unwrap() error { return ErrBlocked }

// RequiredInsertCountError reports a non-canonical or ambiguous encoded
// Required Insert Count.
type RequiredInsertCountError struct {
	Encoded uint64
	Current uint64
	Max     uint64
}

func (e *RequiredInsertCountError) Error() string {
	return "qpack: invalid Required Insert Count encoding"
}

func (e *RequiredInsertCountError) Unwrap() error { return ErrDecompressionFailed }
