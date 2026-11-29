package ikev2

import "errors"

// Sentinel errors returned by the parser and state machine. Callers can use
// errors.Is to distinguish protocol violations from ordinary I/O errors.
var (
	ErrEmptyMessage         = errors.New("ikev2: empty input is not a valid IKE message")
	ErrHeaderTooShort       = errors.New("ikev2: message shorter than 28-byte IKE header")
	ErrBadVersion           = errors.New("ikev2: IKE major version is not 2")
	ErrLengthMismatch       = errors.New("ikev2: header length does not match actual message size")
	ErrPayloadTruncated     = errors.New("ikev2: payload header or body extends past message end")
	ErrTrailingBytes        = errors.New("ikev2: smuggled trailing bytes after payload chain")
	ErrCriticalUnknown      = errors.New("ikev2: critical flag set on unknown payload type")
	ErrBadExchange          = errors.New("ikev2: unsupported or invalid exchange type")
	ErrBadFlags             = errors.New("ikev2: invalid header flags for exchange")
	ErrResponderSPINonZero  = errors.New("ikev2: IKE_SA_INIT request must carry zero responder SPI")
	ErrCookieMissing        = errors.New("ikev2: stateless cookie required before negotiation")
	ErrCookieInvalid        = errors.New("ikev2: cookie MAC verification failed")
	ErrCookieExpired        = errors.New("ikev2: cookie is expired")
	ErrCookieSourceMismatch = errors.New("ikev2: cookie reused from a different source address")
	ErrCookieSPIMismatch    = errors.New("ikev2: cookie bound to a different initiator SPI")
	ErrCookieNonceMismatch  = errors.New("ikev2: cookie bound to a different nonce")
	ErrNoIKE                = errors.New("ikev2: no IKE SA established for initiator SPI")
	ErrReplay               = errors.New("ikev2: message ID is a replay or outside the sliding window")
	ErrSATruncated          = errors.New("ikev2: SA payload is malformed or truncated")
	ErrProposalStructure    = errors.New("ikev2: illegal proposal/transform chaining")
	ErrWeakTransform        = errors.New("ikev2: transform rejected by security baseline (weak algorithm)")
	ErrUnknownTransform     = errors.New("ikev2: unrecognized transform type or ID")
	ErrMissingTransform     = errors.New("ikev2: proposal lacks a mandatory transform type")
	ErrDuplicateTransform   = errors.New("ikev2: proposal contains duplicate transform type")
	ErrBadDOI               = errors.New("ikev2: SA payload domain of interpretation must be zero")
	ErrBadESN               = errors.New("ikev2: unsupported ESN value")
	ErrNoSA                 = errors.New("ikev2: IKE_SA_INIT request does not contain an SA payload")
	ErrUnexpectedResponse   = errors.New("ikev2: state machine only consumes request messages")
)
