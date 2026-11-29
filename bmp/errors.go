package bmp

import "errors"

var (
	ErrTruncated          = errors.New("bmp: truncated message")
	ErrVersion            = errors.New("bmp: unsupported protocol version (must be 3)")
	ErrLength             = errors.New("bmp: invalid length field")
	ErrUnknownMessageType = errors.New("bmp: unknown message type")
	ErrUnknownPeerType    = errors.New("bmp: unknown peer type")
	ErrInvalidFlags       = errors.New("bmp: invalid peer flag combination")
	ErrInvalidView        = errors.New("bmp: peer header does not encode a valid route view")
	ErrInvalidTLV         = errors.New("bmp: malformed TLV")
	ErrInvalidReason      = errors.New("bmp: invalid peer down reason or reason payload")
	ErrInvalidStats       = errors.New("bmp: malformed statistics counter")
	ErrInvalidBGP         = errors.New("bmp: malformed embedded BGP message")
	ErrInvalidBGPType     = errors.New("bmp: unexpected embedded BGP message type")
	ErrUnsupportedAFI     = errors.New("bmp: unsupported address family")
	ErrPeerNotUp          = errors.New("bmp: route monitoring before peer up notification")
	ErrInvalidTransition  = errors.New("bmp: invalid session state transition")
	ErrSessionTerminated  = errors.New("bmp: session already terminated")
	ErrUnknownPeer        = errors.New("bmp: unknown peer")
	ErrUnsupportedMessage = errors.New("bmp: unsupported message type")
	ErrEmptyMessage       = errors.New("bmp: message payload is empty")
	ErrMultiplePayloads   = errors.New("bmp: more than one message payload set")
)
