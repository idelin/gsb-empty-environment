package hip

import "errors"

var (
	ErrBadPacket          = errors.New("hip: malformed packet")
	ErrBadHeader          = errors.New("hip: invalid HIPv2 header")
	ErrBadChecksum        = errors.New("hip: checksum mismatch")
	ErrBadParameter       = errors.New("hip: malformed parameter")
	ErrParameterOrder     = errors.New("hip: parameters are not in strictly ascending type order")
	ErrParameterPadding   = errors.New("hip: non-zero parameter padding")
	ErrPacketTruncated    = errors.New("hip: truncated packet")
	ErrBadVersion         = errors.New("hip: unsupported HIP version")
	ErrBadHIT             = errors.New("hip: invalid or unbound HIT")
	ErrBadHostID          = errors.New("hip: invalid HOST_ID")
	ErrBadSignature       = errors.New("hip: invalid HIP signature")
	ErrBadHMAC            = errors.New("hip: invalid HIP MAC")
	ErrMissingParameter   = errors.New("hip: required parameter is missing")
	ErrPuzzleDifficulty   = errors.New("hip: puzzle difficulty is invalid")
	ErrPuzzleSolution     = errors.New("hip: invalid puzzle solution")
	ErrPuzzleReplay       = errors.New("hip: puzzle solution replay")
	ErrR1Counter          = errors.New("hip: R1_COUNTER mismatch or replay")
	ErrInvalidState       = errors.New("hip: operation is invalid in the current state")
	ErrUpdateReplay       = errors.New("hip: replayed or non-monotonic UPDATE sequence")
	ErrKeyAgreement       = errors.New("hip: ECDH key agreement failed")
	ErrInvalidKeyMaterial = errors.New("hip: invalid key material request")
)
