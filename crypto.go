package mip6rrp

import (
	"crypto/hmac"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/hex"
	"fmt"
	"hash"
	"net/netip"
)

// HashAlgorithm selects the HMAC/hash used by this implementation. RFC 6275's
// interoperable default is SHA-1. SHA-256 is provided for hosts that negotiate
// or configure the stronger mode on both ends.
type HashAlgorithm uint8

const (
	HashSHA1 HashAlgorithm = iota
	HashSHA256
)

func (a HashAlgorithm) String() string {
	switch a {
	case HashSHA1:
		return "SHA-1"
	case HashSHA256:
		return "SHA-256"
	default:
		return fmt.Sprintf("hash algorithm %d", uint8(a))
	}
}

func hashFor(alg HashAlgorithm) (func() hash.Hash, error) {
	switch alg {
	case HashSHA1:
		return sha1.New, nil
	case HashSHA256:
		return sha256.New, nil
	default:
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedHashAlgorithm, uint8(alg))
	}
}

// TokenKind distinguishes the home-address and care-of-address keygen tokens.
type TokenKind uint8

const (
	TokenKindHome TokenKind = iota
	TokenKindCareOf
)

// Token is the 64-bit keygen token carried in a Home Test or Care-of Test.
type Token [8]byte

func (t Token) String() string {
	return hex.EncodeToString(t[:])
}

// Token96 is the 96-bit Binding Authorization Data authenticator.
type Token96 [12]byte

func (t Token96) String() string {
	return hex.EncodeToString(t[:])
}

// DeriveKeygenToken computes:
//
//	First(64, HMAC_hash(Kcn, address | nonce | kind))
//
// where kind is 0 for the home token and 1 for the care-of token.
func DeriveKeygenToken(
	alg HashAlgorithm,
	key []byte,
	addr netip.Addr,
	nonce []byte,
	kind TokenKind,
) (Token, error) {
	var token Token
	if err := validateIPv6Address(addr); err != nil {
		return token, err
	}
	if len(key) == 0 {
		return token, ErrInvalidKey
	}
	if len(nonce) == 0 {
		return token, ErrEmptyNonce
	}
	if kind != TokenKindHome && kind != TokenKindCareOf {
		return token, fmt.Errorf("%w: %d", ErrInvalidTokenKind, uint8(kind))
	}
	newHash, err := hashFor(alg)
	if err != nil {
		return token, err
	}

	addr16 := addr.As16()
	data := make([]byte, 0, len(addr16)+len(nonce)+1)
	data = append(data, addr16[:]...)
	data = append(data, nonce...)
	data = append(data, byte(kind))

	mac := hmac.New(newHash, key)
	_, _ = mac.Write(data)
	sum := mac.Sum(nil)
	copy(token[:], sum[:8])
	return token, nil
}

// DeriveHomeKeygenToken computes the home keygen token for an address and
// nonce.
func DeriveHomeKeygenToken(alg HashAlgorithm, key []byte, home netip.Addr, nonce []byte) (Token, error) {
	return DeriveKeygenToken(alg, key, home, nonce, TokenKindHome)
}

// DeriveCareOfKeygenToken computes the care-of keygen token for an address and
// nonce.
func DeriveCareOfKeygenToken(alg HashAlgorithm, key []byte, careOf netip.Addr, nonce []byte) (Token, error) {
	return DeriveKeygenToken(alg, key, careOf, nonce, TokenKindCareOf)
}

// BindingManagementKey computes the RFC 6275 binding management key:
//
//	Kbm = SHA1(home keygen token | care-of keygen token)
func BindingManagementKey(home, careOf Token) []byte {
	sum := sha1.Sum(append(home[:], careOf[:]...))
	return sum[:]
}

// BindingManagementKeyWithAlgorithm computes Kbm using alg. This keeps the
// key schedule consistent when SHA-256 keygen tokens are configured.
func BindingManagementKeyWithAlgorithm(alg HashAlgorithm, home, careOf Token) ([]byte, error) {
	if alg == HashSHA1 {
		return BindingManagementKey(home, careOf), nil
	}
	if alg != HashSHA256 {
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedHashAlgorithm, uint8(alg))
	}
	digest := sha256.Sum256(append(home[:], careOf[:]...))
	return digest[:], nil
}

func bindingAuthenticator(
	alg HashAlgorithm,
	kbm []byte,
	careOfAddr netip.Addr,
	correspondentAddr netip.Addr,
	messagePrefix []byte,
) (Token96, error) {
	var out Token96
	if len(kbm) == 0 {
		return out, ErrInvalidKey
	}
	if err := validateIPv6Address(careOfAddr); err != nil {
		return out, err
	}
	if err := validateIPv6Address(correspondentAddr); err != nil {
		return out, err
	}
	newHash, err := hashFor(alg)
	if err != nil {
		return out, err
	}

	coa := careOfAddr.As16()
	cn := correspondentAddr.As16()
	data := make([]byte, 0, len(coa)+len(cn)+len(messagePrefix))
	data = append(data, coa[:]...)
	data = append(data, cn[:]...)
	data = append(data, messagePrefix...)

	mac := hmac.New(newHash, kbm)
	_, _ = mac.Write(data)
	sum := mac.Sum(nil)
	copy(out[:], sum[:12])
	return out, nil
}

func constantTimeEqual(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	return subtle.ConstantTimeCompare(a, b) == 1
}

func validateIPv6Address(addr netip.Addr) error {
	if !addr.IsValid() || !addr.Is6() || addr.Is4In6() {
		return fmt.Errorf("%w: %s", ErrInvalidIPv6Address, addr)
	}
	return nil
}
