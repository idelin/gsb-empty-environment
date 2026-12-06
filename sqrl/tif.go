// Package sqrl implements the server side of the SQRL (Secure Quick Reliable
// Login) passwordless authentication protocol together with the account
// state machine (active / disabled / removed) required by a high-security
// identity gateway.
//
// The package is built only on the Go standard library. It provides:
//
//   - cryptographically random, MAC-protected, expiring, optionally IP-bound
//     one-time challenge nuts;
//   - parsing of the Base64url client transaction (ver, cmd, opt and the
//     idk/pidk/suk/vuk keys), the echoed server transaction and the
//     ids/pids/urs Ed25519 signatures;
//   - strict Ed25519 verification over the exact original
//     client+server wire bytes;
//   - identity key rotation with previous-key (pids) ownership checks;
//   - URS/VUK-gated enable/remove operations;
//   - precise TIF (Transaction Information Flags) bitmap encoding;
//   - atomic single-use nut consumption with a next-hop nut on every
//     processed transaction;
//   - a thread-safe in-memory account store and an net/http adapter.
//
// A complete protocol walk-through and attack coverage live in the package
// tests (*_test.go), including full login, key rotation migration,
// disable/enable/remove and replay/privilege-escalation attacks.
package sqrl

import (
	"fmt"
	"strconv"
	"strings"
)

// TIF is the SQRL Transaction Information Flags bitmap. Only the flags used by
// this server implementation are defined; their numeric values are fixed by
// the SQRL wire specification and must not be renumbered.
type TIF uint16

const (
	// TIFIDMatch (0x0001) means the payload idk matched the account's
	// currently registered identity key.
	TIFIDMatch TIF = 0x0001

	// TIFPreviousIDMatch (0x0002) means the payload pidk matched a
	// currently registered or historical identity key of an account.
	TIFPreviousIDMatch TIF = 0x0002

	// TIFIPMatched (0x0004) means the request source IP matched the IP
	// bound to the consumed nut (or the nut was issued without IP binding).
	TIFIPMatched TIF = 0x0004

	// TIFSQRLDisabled (0x0008) means the target account's SQRL
	// authentication is currently disabled.
	TIFSQRLDisabled TIF = 0x0008

	// TIFCommandFailed (0x0040) means a well-formed, authentic request
	// could not be executed because of account state or policy.
	TIFCommandFailed TIF = 0x0040

	// TIFClientFailure (0x0080) means the client transaction failed
	// structural or cryptographic validation (bad encoding, version,
	// unknown command or signature verification).
	TIFClientFailure TIF = 0x0080
)

// Has reports whether all bits in flag are set in t.
func (t TIF) Has(flag TIF) bool { return t&flag == flag && flag != 0 }

// With returns t with flag set.
func (t TIF) With(flag TIF) TIF { return t | flag }

// Without returns t with flag cleared.
func (t TIF) Without(flag TIF) TIF { return t &^ flag }

// Hex encodes the bitmap as the four uppercase hexadecimal digits used in
// SQRL server transactions (for example "0005").
func (t TIF) Hex() string { return fmt.Sprintf("%04X", uint16(t)) }

// String renders the bitmap together with its hex encoding.
func (t TIF) String() string { return "TIF(0x" + t.Hex() + ")" }

// Names returns the symbolic names of every defined flag present in t.
func (t TIF) Names() []string {
	var names []string
	for _, f := range []struct {
		bit  TIF
		name string
	}{
		{TIFIDMatch, "ID_MATCH"},
		{TIFPreviousIDMatch, "PREVIOUS_ID_MATCH"},
		{TIFIPMatched, "IP_MATCH"},
		{TIFSQRLDisabled, "SQRL_DISABLED"},
		{TIFCommandFailed, "COMMAND_FAILED"},
		{TIFClientFailure, "CLIENT_FAILURE"},
	} {
		if t.Has(f.bit) {
			names = append(names, f.name)
		}
	}
	return names
}

// ParseTIF decodes a hexadecimal TIF value. A leading "0x" prefix and
// surrounding whitespace are accepted.
func ParseTIF(s string) (TIF, error) {
	s = strings.TrimSpace(s)
	s = strings.TrimPrefix(s, "0x")
	s = strings.TrimPrefix(s, "0X")
	v, err := strconv.ParseUint(s, 16, 16)
	if err != nil {
		return 0, fmt.Errorf("sqrl: invalid TIF %q: %w", s, err)
	}
	return TIF(v), nil
}
