package aceoscore

import (
	"crypto/rand"
	"io"
	"time"
)

// CWTProtector is the injection seam for the CBOR/COSE protection boundary:
// the caller wires in their COSE signature verification and/or decryption
// stack (RFC 9052 COSE_Sign1 / COSE_Encrypt0, application-level checks) and
// returns the verified, decrypted CBOR CWT claims set. The package itself
// only implements the CWT/ACE/OSCORE logic and never links an external CBOR or
// COSE library.
type CWTProtector interface {
	// UnprotectCWT takes the raw access-token bytes (the value of the
	// authz-info access_token parameter) and returns the CBOR encoding of the
	// CWT claims map.
	UnprotectCWT(token []byte) (claimsCBOR []byte, err error)
}

// PassthroughProtector accepts a token that is already a plain CBOR CWT
// claims map. It is useful for tests and deployments where the transport or
// an upstream component has already verified COSE protection.
type PassthroughProtector struct{}

// UnprotectCWT implements CWTProtector.
func (PassthroughProtector) UnprotectCWT(token []byte) ([]byte, error) {
	return token, nil
}

// CTIRevoker is an optional capability implemented by CTI stores that support
// explicit token revocation.
type CTIRevoker interface {
	Revoke(cti []byte)
}

// EntropySource produces cryptographically random bytes. The default uses
// crypto/rand.
type EntropySource interface {
	Read(p []byte) (int, error)
}

// NegotiationGenerator produces the fresh server nonce N2 and the RS-assigned
// Recipient ID ID2 for each /authz-info exchange. Tests inject deterministic
// implementations.
type NegotiationGenerator interface {
	GenerateNonce() ([]byte, error)
	GenerateServerRecipientID() ([]byte, error)
}

// CryptoNegotiationGenerator is the production generator backed by
// crypto/rand. N2 defaults to 16 bytes (above the 8-byte floor); ID2 defaults
// to 7 bytes, the RFC 8613 maximum Sender ID length for the mandatory
// AES-CCM-16-64-128 suite (AEAD nonce length 13 minus 6).
type CryptoNegotiationGenerator struct {
	Rand           io.Reader
	NonceLength    int
	RecipientIDLen int
}

// NewCryptoNegotiationGenerator returns a generator with secure defaults.
func NewCryptoNegotiationGenerator() *CryptoNegotiationGenerator {
	return &CryptoNegotiationGenerator{
		Rand:           rand.Reader,
		NonceLength:    16,
		RecipientIDLen: 7,
	}
}

func (g *CryptoNegotiationGenerator) randReader() io.Reader {
	if g.Rand != nil {
		return g.Rand
	}
	return rand.Reader
}

func (g *CryptoNegotiationGenerator) generate(n int) ([]byte, error) {
	if n < 1 {
		n = 16
	}
	buf := make([]byte, n)
	if _, err := io.ReadFull(g.randReader(), buf); err != nil {
		return nil, wrap(ErrNonceInvalid, "random generation failed: %v", err)
	}
	return buf, nil
}

// GenerateNonce implements NegotiationGenerator.
func (g *CryptoNegotiationGenerator) GenerateNonce() ([]byte, error) {
	n := g.NonceLength
	if n < MinNonceLength {
		n = MinNonceLength
	}
	return g.generate(n)
}

// GenerateServerRecipientID implements NegotiationGenerator.
func (g *CryptoNegotiationGenerator) GenerateServerRecipientID() ([]byte, error) {
	n := g.RecipientIDLen
	if n < 1 {
		n = 7
	}
	return g.generate(n)
}

// DeterministicGenerator returns scripted N2/ID2 values for tests. If a value
// slice is shorter than the requested output it is returned as-is.
type DeterministicGenerator struct {
	N2  []byte
	ID2 []byte
}

// GenerateNonce implements NegotiationGenerator.
func (d DeterministicGenerator) GenerateNonce() ([]byte, error) {
	return append([]byte(nil), d.N2...), nil
}

// GenerateServerRecipientID implements NegotiationGenerator.
func (d DeterministicGenerator) GenerateServerRecipientID() ([]byte, error) {
	return append([]byte(nil), d.ID2...), nil
}

// Clock returns the current time; nil falls back to time.Now.
func defaultClock() func() time.Time { return time.Now }
