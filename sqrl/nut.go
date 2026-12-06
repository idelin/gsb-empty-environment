package sqrl

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"time"
)

const (
	// nutTokenVersion is the binary nut token format version.
	nutTokenVersion byte = 1

	// nutNonceSize is the high-entropy random challenge size (256 bits).
	nutNonceSize = 32

	// nutMACSize is the HMAC-SHA256 tag size.
	nutMACSize = sha256.Size

	// DefaultNutTTL is the default challenge lifetime.
	DefaultNutTTL = 5 * time.Minute
)

// Nut is a minted one-time challenge. The Token is the opaque Sqrl64 value
// embedded in the server echo transaction; the structured fields are used by
// the engine for expiry and IP-binding enforcement.
type Nut struct {
	// Token is the self-authenticating nut token handed to the client.
	Token string
	// Nonce is the 256-bit random challenge embedded in the token.
	Nonce []byte
	// IssuedAt is the mint time.
	IssuedAt time.Time
	// ExpiresAt is the absolute expiry time.
	ExpiresAt time.Time
	// BoundIP is the optional source-IP binding (empty means unbound).
	BoundIP string
}

// Challenge is the first-hop challenge material returned to a gateway. The
// Server string is the Base64url server transaction the client must echo as
// the server form parameter and cover with its signatures.
type Challenge struct {
	// Nut is the structured challenge.
	Nut *Nut
	// Server is the encoded initial server echo ticket.
	Server string
	// IssuedAt mirrors Nut.IssuedAt.
	IssuedAt time.Time
}

type nutRecord struct {
	nut      *Nut
	consumed bool
}

// MintChallenge creates a fresh high-entropy nut and its initial server echo
// ticket. clientIP optionally binds the nut to the request source IP; pass an
// empty string to disable IP binding for this challenge.
//
// The returned nut is recorded atomically as unconsumed. Every successful
// Process consumes a nut exactly once and returns a next-hop Challenge.
func (e *Engine) MintChallenge(clientIP string) (*Challenge, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	now := e.now()
	nut, err := e.mintNutLocked(clientIP, now)
	if err != nil {
		return nil, err
	}
	return &Challenge{
		Nut:      nut,
		Server:   EncodeServerTicket(nut.Token, 0),
		IssuedAt: now,
	}, nil
}

// MintNut is the lower-level challenge mint that returns only the Nut.
func (e *Engine) MintNut(clientIP string) (*Nut, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.mintNutLocked(clientIP, e.now())
}

func (e *Engine) mintNutLocked(clientIP string, now time.Time) (*Nut, error) {
	nonce := make([]byte, nutNonceSize)
	if _, err := rand.Read(nonce); err != nil {
		return nil, err
	}
	expiresAt := now.Add(e.nutTTL)
	token, err := sealNutToken(e.secret, nonce, expiresAt, clientIP)
	if err != nil {
		return nil, err
	}
	nut := &Nut{
		Token:     token,
		Nonce:     append([]byte(nil), nonce...),
		IssuedAt:  now,
		ExpiresAt: expiresAt,
		BoundIP:   clientIP,
	}
	e.nuts[hex.EncodeToString(nonce)] = &nutRecord{nut: nut}
	return nut, nil
}

// issueNextLocked mints the next-hop nut and encodes the response server
// ticket carrying the final TIF bitmap. Caller must hold e.mu.
func (e *Engine) issueNextLocked(clientIP string, now time.Time, tif TIF) (*Challenge, string) {
	nut, err := e.mintNutLocked(clientIP, now)
	if err != nil {
		// rand.Read failure is effectively impossible; return an empty
		// challenge rather than panicking inside the state machine.
		return nil, ""
	}
	server := EncodeServerTicket(nut.Token, tif)
	return &Challenge{Nut: nut, Server: server, IssuedAt: now}, server
}

// claimNutLocked validates the presented nut token and atomically marks its
// record consumed. The check-and-set happens under the engine mutex, so
// concurrent replays of the same nut are serialized and exactly one caller
// observes the unconsumed state.
//
// A structurally valid token is marked consumed even when expiry or IP binding
// fails, so a rejected attempt can never be retried with the same nut.
// Caller must hold e.mu.
func (e *Engine) claimNutLocked(token, clientIP string, now time.Time) (*nutRecord, error) {
	nonce, expiresAt, _, err := openNutToken(e.secret, token)
	if err != nil {
		return nil, err
	}
	record := e.nuts[hex.EncodeToString(nonce)]
	if record == nil {
		return nil, ErrNutNotFound
	}
	if record.consumed {
		return record, ErrNutReplay
	}
	// Atomic one-time claim: flip the flag before any policy check.
	record.consumed = true

	if !now.Before(expiresAt) {
		return record, ErrNutExpired
	}
	if record.nut.BoundIP != "" && clientIP != "" && record.nut.BoundIP != clientIP {
		return record, ErrIPMismatch
	}
	return record, nil
}

// PruneNuts removes nut records whose validity window has elapsed. It returns
// the number of records removed. A gateway may call this periodically; the
// engine is also safe without it because rejected/expired nuts never grant
// access.
func (e *Engine) PruneNuts() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	now := e.now()
	removed := 0
	for key, record := range e.nuts {
		if !now.Before(record.nut.ExpiresAt) {
			delete(e.nuts, key)
			removed++
		}
	}
	return removed
}

// NutCount returns the number of retained nut records (test/ops helper).
func (e *Engine) NutCount() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return len(e.nuts)
}

// sealNutToken serializes and authenticates a nut token:
//
//	version(1) | nonce(32) | expiresAtUnixNano(8, BE) | ipLen(2, BE) | ip |
//	HMAC-SHA256(secret, prefix)(32)
//
// The whole binary structure is Base64url encoded. The 256-bit random nonce
// makes enumeration infeasible; the HMAC tag makes tokens unforgeable and
// binds expiry and optional IP binding to the server secret (anti-enumeration
// MAC).
func sealNutToken(secret, nonce []byte, expiresAt time.Time, clientIP string) (string, error) {
	ipBytes := []byte(clientIP)
	if len(ipBytes) > 0xffff {
		return "", errors.New("sqrl: nut IP binding too long")
	}
	prefix := make([]byte, 0, 1+nutNonceSize+8+2+len(ipBytes))
	prefix = append(prefix, nutTokenVersion)
	prefix = append(prefix, nonce...)
	var timestamp [8]byte
	binary.BigEndian.PutUint64(timestamp[:], uint64(expiresAt.UnixNano()))
	prefix = append(prefix, timestamp[:]...)
	var length [2]byte
	binary.BigEndian.PutUint16(length[:], uint16(len(ipBytes)))
	prefix = append(prefix, length[:]...)
	prefix = append(prefix, ipBytes...)

	mac := hmac.New(sha256.New, secret)
	_, _ = mac.Write(prefix)
	tag := mac.Sum(nil)

	full := make([]byte, 0, len(prefix)+nutMACSize)
	full = append(full, prefix...)
	full = append(full, tag...)
	return b64urlEncode(full), nil
}

// openNutToken verifies the HMAC tag in constant time and parses the token.
func openNutToken(secret []byte, token string) (nonce []byte, expiresAt time.Time, clientIP string, err error) {
	raw, decodeErr := b64urlDecode(token)
	if decodeErr != nil {
		return nil, time.Time{}, "", ErrInvalidNut
	}
	minLength := 1 + nutNonceSize + 8 + 2 + nutMACSize
	if len(raw) < minLength {
		return nil, time.Time{}, "", ErrInvalidNut
	}
	body := raw[:len(raw)-nutMACSize]
	tag := raw[len(raw)-nutMACSize:]

	mac := hmac.New(sha256.New, secret)
	_, _ = mac.Write(body)
	expected := mac.Sum(nil)
	if !hmac.Equal(tag, expected) {
		return nil, time.Time{}, "", ErrInvalidNut
	}
	if body[0] != nutTokenVersion {
		return nil, time.Time{}, "", ErrInvalidNut
	}
	pos := 1
	nonce = append([]byte(nil), body[pos:pos+nutNonceSize]...)
	pos += nutNonceSize
	expiresAt = time.Unix(0, int64(binary.BigEndian.Uint64(body[pos:pos+8])))
	pos += 8
	ipLength := int(binary.BigEndian.Uint16(body[pos : pos+2]))
	pos += 2
	if pos+ipLength != len(body) {
		return nil, time.Time{}, "", ErrInvalidNut
	}
	clientIP = string(body[pos : pos+ipLength])
	return nonce, expiresAt, clientIP, nil
}
