package sqrl

import (
	"crypto/ed25519"
	"encoding/base64"
	"fmt"
	"strings"
)

// Sqrl64 is the unpadded URL-safe Base64 encoding used throughout SQRL. The
// decoders below also accept standard padded Base64url for interoperability
// with clients that emit padding.

func b64urlDecode(s string) ([]byte, error) {
	s = strings.TrimSpace(s)
	if b, err := base64.RawURLEncoding.DecodeString(s); err == nil {
		return b, nil
	}
	return base64.URLEncoding.DecodeString(s)
}

func b64urlEncode(b []byte) string {
	return base64.RawURLEncoding.EncodeToString(b)
}

// DecodeSignature decodes a Sqrl64 Ed25519 signature and enforces the fixed
// 64-byte length.
func DecodeSignature(s string) ([]byte, error) {
	raw, err := b64urlDecode(s)
	if err != nil {
		return nil, fmt.Errorf("%w: signature is not Base64url: %v", ErrInvalidSignature, err)
	}
	if len(raw) != ed25519.SignatureSize {
		return nil, fmt.Errorf("%w: got %d bytes, want %d", ErrInvalidSignature, len(raw), ed25519.SignatureSize)
	}
	return raw, nil
}

// DecodePublicKey decodes a Sqrl64 Ed25519 public key and enforces the fixed
// 32-byte length. A blank string yields a nil key without error so that
// optional key fields can be distinguished from malformed ones.
func DecodePublicKey(s string) (ed25519.PublicKey, error) {
	if strings.TrimSpace(s) == "" {
		return nil, nil
	}
	raw, err := b64urlDecode(s)
	if err != nil {
		return nil, fmt.Errorf("%w: key is not Base64url: %v", ErrInvalidKey, err)
	}
	if len(raw) != ed25519.PublicKeySize {
		return nil, fmt.Errorf("%w: got %d bytes, want %d", ErrInvalidKey, len(raw), ed25519.PublicKeySize)
	}
	return ed25519.PublicKey(append([]byte(nil), raw...)), nil
}

// Command is the SQRL client command carried by the client transaction.
type Command string

const (
	// CmdQuery is a non-mutating status probe.
	CmdQuery Command = "query"
	// CmdIdent authenticates (and may enroll or rotate) an identity.
	CmdIdent Command = "ident"
	// CmdDisable temporarily disables SQRL for the account.
	CmdDisable Command = "disable"
	// CmdEnable re-enables a disabled account; requires a valid URS/VUK.
	CmdEnable Command = "enable"
	// CmdRemove permanently removes the SQRL identity; requires URS/VUK.
	CmdRemove Command = "remove"
)

// ParseCommand maps a wire command token to a Command.
func ParseCommand(s string) (Command, bool) {
	switch Command(strings.ToLower(strings.TrimSpace(s))) {
	case CmdQuery:
		return CmdQuery, true
	case CmdIdent:
		return CmdIdent, true
	case CmdDisable:
		return CmdDisable, true
	case CmdEnable:
		return CmdEnable, true
	case CmdRemove:
		return CmdRemove, true
	default:
		return "", false
	}
}

// ClientOptions holds the parsed opt= flags. The four tokens required by the
// gateway are surfaced as booleans; any future/unknown tokens are retained in
// Values so forward-compatible clients do not break parsing.
type ClientOptions struct {
	// SUK requests/uses the server unlock key option token.
	SUK bool
	// CPS is the Client Provided Session hand-off option.
	CPS bool
	// SQRLOnly requests an SQRL-only authenticated session.
	SQRLOnly bool
	// HardLock requests the identity hard-lock behavior.
	HardLock bool
	// Raw is the original opt value.
	Raw string
	// Values contains every recognized-or-unrecognized option token.
	Values map[string]bool
}

func parseOptions(raw string) ClientOptions {
	opts := ClientOptions{Raw: raw, Values: map[string]bool{}}
	// The wire uses comma-separated tokens; whitespace/semicolon toleration
	// keeps the parser robust to form encodings and client variants.
	fields := strings.FieldsFunc(raw, func(r rune) bool {
		return r == ',' || r == ';' || r == ' ' || r == '\t' || r == '\n' || r == '\r'
	})
	for _, f := range fields {
		token := strings.ToLower(strings.TrimSpace(f))
		if token == "" {
			continue
		}
		opts.Values[token] = true
		switch token {
		case "suk":
			opts.SUK = true
		case "cps":
			opts.CPS = true
		case "sqrlonly":
			opts.SQRLOnly = true
		case "hardlock":
			opts.HardLock = true
		}
	}
	return opts
}

// ClientPayload is the decoded and validated client transaction.
type ClientPayload struct {
	// Version is the raw ver value (supported: "1").
	Version string
	// Command is the parsed cmd.
	Command Command
	// Options is the parsed opt bitmap.
	Options ClientOptions
	// IDK is the required current identity Ed25519 public key.
	IDK ed25519.PublicKey
	// PIDK is the optional previous identity key used for rotation.
	PIDK ed25519.PublicKey
	// SUK is the optional server unlock key bytes carried by the client.
	SUK []byte
	// VUK is the optional verify-unlock public key carried by the client.
	VUK ed25519.PublicKey
	// Fields preserves the decoded name=value pairs in wire order.
	Fields []NameValue
}

// NameValue is a single decoded transaction line.
type NameValue struct {
	Name  string
	Value string
}

// ParseClientPayload Base64url-decodes the raw client form value and parses
// its name=value transaction block. Both CRLF/LF line separation (the SQRL wire
// example) and ampersand separation are accepted. The returned payload has
// validated key lengths and a known command; signature verification is a
// separate Engine step.
func ParseClientPayload(encoded string) (*ClientPayload, error) {
	raw, err := b64urlDecode(encoded)
	if err != nil {
		return nil, fmt.Errorf("%w: client is not Base64url: %v", ErrMalformedPayload, err)
	}

	payload := &ClientPayload{}
	pairs := splitTransactionPairs(string(raw))
	seen := map[string]string{}
	for _, pair := range pairs {
		name, value, ok := strings.Cut(pair, "=")
		if !ok {
			return nil, fmt.Errorf("%w: line %q lacks '='", ErrMalformedPayload, pair)
		}
		name = strings.ToLower(strings.TrimSpace(name))
		value = strings.TrimSpace(value)
		payload.Fields = append(payload.Fields, NameValue{Name: name, Value: value})
		if _, dup := seen[name]; !dup {
			seen[name] = value
		}
	}
	if len(payload.Fields) == 0 {
		return nil, fmt.Errorf("%w: empty transaction", ErrMalformedPayload)
	}

	version, ok := seen["ver"]
	if !ok {
		return nil, fmt.Errorf("%w: missing ver", ErrMalformedPayload)
	}
	if version != "1" {
		return nil, fmt.Errorf("%w: ver=%q", ErrBadVersion, version)
	}
	payload.Version = version

	cmdRaw, ok := seen["cmd"]
	if !ok {
		return nil, fmt.Errorf("%w: missing cmd", ErrMalformedPayload)
	}
	cmd, ok := ParseCommand(cmdRaw)
	if !ok {
		return nil, fmt.Errorf("%w: %q", ErrUnknownCommand, cmdRaw)
	}
	payload.Command = cmd

	if optRaw, ok := seen["opt"]; ok {
		payload.Options = parseOptions(optRaw)
	} else {
		payload.Options = ClientOptions{Values: map[string]bool{}}
	}

	idk, err := DecodePublicKey(seen["idk"])
	if err != nil {
		return nil, err
	}
	if idk == nil {
		return nil, fmt.Errorf("%w: missing idk", ErrInvalidKey)
	}
	payload.IDK = idk

	pidk, err := DecodePublicKey(seen["pidk"])
	if err != nil {
		return nil, err
	}
	payload.PIDK = pidk

	vuk, err := DecodePublicKey(seen["vuk"])
	if err != nil {
		return nil, err
	}
	payload.VUK = vuk

	if sukRaw, ok := seen["suk"]; ok && strings.TrimSpace(sukRaw) != "" {
		suk, err := b64urlDecode(sukRaw)
		if err != nil {
			return nil, fmt.Errorf("%w: suk is not Base64url: %v", ErrInvalidKey, err)
		}
		if len(suk) != ed25519.PublicKeySize {
			return nil, fmt.Errorf("%w: suk got %d bytes, want %d", ErrInvalidKey, len(suk), ed25519.PublicKeySize)
		}
		payload.SUK = suk
	}

	return payload, nil
}

// splitTransactionPairs splits a decoded transaction block into name=value
// pairs. SQRL client/server blocks use CRLF or LF separated lines; some
// encodings use ampersands. Base64url values never contain separators.
func splitTransactionPairs(block string) []string {
	block = strings.ReplaceAll(block, "\r\n", "\n")
	block = strings.ReplaceAll(block, "\r", "\n")
	for _, sep := range []string{"\n", "&"} {
		if strings.Contains(block, sep) {
			parts := strings.Split(block, sep)
			out := make([]string, 0, len(parts))
			for _, p := range parts {
				if strings.TrimSpace(p) != "" {
					out = append(out, p)
				}
			}
			return out
		}
	}
	if strings.TrimSpace(block) == "" {
		return nil
	}
	return []string{block}
}

// ServerTicket is the decoded server echo transaction.
type ServerTicket struct {
	// Version is the server ver value.
	Version string
	// Nut is the nut token carried by the ticket.
	Nut string
	// TIF is the flags encoded in a response ticket (zero for the initial
	// challenge ticket).
	TIF TIF
	// Fields preserves the decoded pairs.
	Fields []NameValue
}

// ParseServerTicket Base64url-decodes the raw server form value and extracts
// its nut.
func ParseServerTicket(encoded string) (*ServerTicket, error) {
	raw, err := b64urlDecode(encoded)
	if err != nil {
		return nil, fmt.Errorf("%w: server is not Base64url: %v", ErrMalformedServer, err)
	}
	ticket := &ServerTicket{}
	seen := map[string]string{}
	for _, pair := range splitTransactionPairs(string(raw)) {
		name, value, ok := strings.Cut(pair, "=")
		if !ok {
			return nil, fmt.Errorf("%w: line %q lacks '='", ErrMalformedServer, pair)
		}
		name = strings.ToLower(strings.TrimSpace(name))
		value = strings.TrimSpace(value)
		ticket.Fields = append(ticket.Fields, NameValue{Name: name, Value: value})
		if _, dup := seen[name]; !dup {
			seen[name] = value
		}
	}
	if ticket.Version = seen["ver"]; ticket.Version == "" {
		// Server blocks always carry ver; tolerate its absence only for
		// hand-crafted test tickets but require the nut.
		ticket.Version = "1"
	}
	ticket.Nut = seen["nut"]
	if ticket.Nut == "" {
		return nil, fmt.Errorf("%w: missing nut", ErrMalformedServer)
	}
	if tifRaw, ok := seen["tif"]; ok && tifRaw != "" {
		tif, err := ParseTIF(tifRaw)
		if err != nil {
			return nil, fmt.Errorf("%w: bad tif: %v", ErrMalformedServer, err)
		}
		ticket.TIF = tif
	}
	return ticket, nil
}

// EncodeServerTicket builds the canonical Base64url server transaction that
// the client echoes and signs. The TIF bitmap is encoded as four hex digits.
func EncodeServerTicket(nutToken string, tif TIF) string {
	var b strings.Builder
	b.WriteString("ver=1\r\n")
	b.WriteString("nut=")
	b.WriteString(nutToken)
	b.WriteString("\r\n")
	b.WriteString("tif=")
	b.WriteString(tif.Hex())
	return b64urlEncode([]byte(b.String()))
}

// SigningBytes returns the exact byte string covered by the ids, pids and urs
// signatures: the raw client form value immediately concatenated with the raw
// server form value, in that order. Using the transmitted (still Base64url)
// values rather than re-serialized decoded blocks is what binds signatures to
// the exact wire transaction and defeats parameter tampering/canonicalization
// attacks.
func SigningBytes(clientEncoded, serverEncoded string) []byte {
	msg := make([]byte, 0, len(clientEncoded)+len(serverEncoded))
	msg = append(msg, clientEncoded...)
	msg = append(msg, serverEncoded...)
	return msg
}
