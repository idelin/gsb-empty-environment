package sqrl

import "errors"

// Sentinel errors describing every rejection the engine can produce. Callers
// should use errors.Is to branch on the failure class; *RejectError additionally
// carries the TIF bitmap encoded into the transaction response.
var (
	// ErrBadVersion indicates an unsupported client protocol version.
	ErrBadVersion = errors.New("sqrl: unsupported client version")

	// ErrUnknownCommand indicates a cmd value outside query/ident/disable/
	// enable/remove.
	ErrUnknownCommand = errors.New("sqrl: unknown command")

	// ErrMalformedPayload indicates the Base64url client block cannot be
	// decoded or does not contain valid name=value lines.
	ErrMalformedPayload = errors.New("sqrl: malformed client payload")

	// ErrMalformedServer indicates the echoed server transaction cannot be
	// decoded or lacks its nut.
	ErrMalformedServer = errors.New("sqrl: malformed server echo")

	// ErrInvalidKey indicates a decoded idk/pidk/suk/vuk is not a 32-byte
	// Ed25519 public key.
	ErrInvalidKey = errors.New("sqrl: invalid Ed25519 public key")

	// ErrMissingSignature indicates a required ids/pids/urs parameter is
	// absent or empty.
	ErrMissingSignature = errors.New("sqrl: missing required signature")

	// ErrInvalidSignature indicates an ids signature does not verify against
	// the payload idk over the exact client+server wire bytes.
	ErrInvalidSignature = errors.New("sqrl: ids signature verification failed")

	// ErrPIDSRequired indicates pidk was supplied without a matching pids.
	ErrPIDSRequired = errors.New("sqrl: pidk present but pids signature missing")

	// ErrInvalidPIDS indicates the pids signature does not verify against the
	// supplied pidk.
	ErrInvalidPIDS = errors.New("sqrl: pids signature verification failed")

	// ErrURSMissing indicates enable/remove was requested without a urs.
	ErrURSMissing = errors.New("sqrl: urs signature is required for this command")

	// ErrInvalidURS indicates the urs does not verify against the account's
	// registered vuk.
	ErrInvalidURS = errors.New("sqrl: urs signature verification failed against registered vuk")

	// ErrVUKNotRegistered indicates the account has no registered unlock key,
	// so no URS can be accepted.
	ErrVUKNotRegistered = errors.New("sqrl: account has no registered vuk")

	// ErrInvalidNut indicates a nut token fails decoding or its HMAC tag.
	ErrInvalidNut = errors.New("sqrl: invalid nut token (encoding or MAC mismatch)")

	// ErrNutNotFound indicates a MAC-valid nut whose record is unknown to the
	// engine (for example after a restart or pruning).
	ErrNutNotFound = errors.New("sqrl: unknown nut")

	// ErrNutReplay indicates a nut that has already been atomically consumed.
	ErrNutReplay = errors.New("sqrl: nut already consumed (replay rejected)")

	// ErrNutExpired indicates a nut past its validity window.
	ErrNutExpired = errors.New("sqrl: nut expired")

	// ErrIPMismatch indicates the request source IP differs from the nut's
	// bound IP.
	ErrIPMismatch = errors.New("sqrl: source IP does not match nut binding")

	// ErrUnknownIdentity indicates the presented idk is not registered.
	ErrUnknownIdentity = errors.New("sqrl: identity is not registered")

	// ErrPreviousIdentity indicates a pidk that is not a current or historical
	// key of any account.
	ErrPreviousIdentity = errors.New("sqrl: pidk does not belong to any registered account")

	// ErrIdentityRetired indicates the presented idk is a rotated-away
	// historical key rather than the account's current identity.
	ErrIdentityRetired = errors.New("sqrl: identity key has been rotated and is no longer current")

	// ErrAccountDisabled indicates the target account has SQRL disabled.
	ErrAccountDisabled = errors.New("sqrl: account SQRL authentication is disabled")

	// ErrAccountRemoved indicates the target account's SQRL identity has been
	// removed.
	ErrAccountRemoved = errors.New("sqrl: account SQRL identity has been removed")

	// ErrIDKConflict indicates a rotation target key is already bound to a
	// different account.
	ErrIDKConflict = errors.New("sqrl: identity key is already bound to another account")

	// ErrRotationSameKey indicates a rotation whose new idk equals its pidk.
	ErrRotationSameKey = errors.New("sqrl: rotation idk must differ from pidk")

	// ErrAccountExists indicates provisioning an identity key that is already
	// registered (current or historical).
	ErrAccountExists = errors.New("sqrl: account already exists for identity key")

	// ErrAccountState indicates an account is in an unhandled state.
	ErrAccountState = errors.New("sqrl: account in unrecognized state")
)

// RejectError is returned by Engine.Process for every rejected transaction.
// It wraps the matching sentinel error and carries the TIF bitmap that the
// engine attaches to the next server transaction.
type RejectError struct {
	// Code is a short machine-readable rejection class.
	Code string
	// TIF is the bitmap encoded in the response for this rejection.
	TIF TIF
	// Err is the underlying sentinel error.
	Err error
}

// Error implements error.
func (e *RejectError) Error() string {
	if e == nil {
		return "sqrl: rejection"
	}
	if e.Err != nil {
		return "sqrl: " + e.Code + ": " + e.Err.Error()
	}
	return "sqrl: " + e.Code
}

// Unwrap exposes the wrapped sentinel for errors.Is/errors.As.
func (e *RejectError) Unwrap() error { return e.Err }

func rejectError(code string, tif TIF, sentinel error) *RejectError {
	return &RejectError{Code: code, TIF: tif, Err: sentinel}
}
