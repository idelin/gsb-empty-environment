package stirshaken

import (
	"crypto/ecdsa"
	"encoding/json"
	"fmt"
)

// IdentitySigner mints STIR/SHAKEN Identity header values with an ES256 P-256
// key and an x5u/info URL. It is the signing counterpart of Verifier and is
// primarily intended for tests and SIP authentication services.
type IdentitySigner struct {
	// Key is the P-256 private key matching the leaf certificate public key.
	Key *ecdsa.PrivateKey
	// X5U is the HTTPS certificate URL; it is emitted both as the JWS
	// protected header x5u member and as the SIP info parameter (exact match).
	X5U string
}

// NewIdentitySigner constructs a signer.
func NewIdentitySigner(key *ecdsa.PrivateKey, x5u string) *IdentitySigner {
	return &IdentitySigner{Key: key, X5U: x5u}
}

// ProtectedHeaderJSON returns the exact protected header bytes used by this
// signer (field order alg, typ, ppt, x5u).
func (s *IdentitySigner) ProtectedHeaderJSON() []byte {
	h := JWSHeader{Alg: RequiredAlg, Typ: RequiredTyp, Ppt: RequiredPPT, X5U: s.X5U}
	b, err := json.Marshal(h)
	if err != nil {
		panic(fmt.Sprintf("stirshaken: marshal protected header: %v", err))
	}
	return b
}

// IdentityParameters renders the SIP Identity parameters suffix.
func (s *IdentitySigner) IdentityParameters() string {
	return fmt.Sprintf(";info=<%s>;alg=%s;ppt=%s", s.X5U, RequiredAlg, RequiredPPT)
}

// SignFullIdentity serializes claims with the RFC 8225 §9 canonical JSON and
// returns a complete Identity header value (full JWS plus parameters).
func (s *IdentitySigner) SignFullIdentity(claims *Claims) (string, error) {
	payload, err := CanonicalClaimsJSON(claims)
	if err != nil {
		return "", err
	}
	token, err := SignJWSCompact(s.Key, s.ProtectedHeaderJSON(), payload)
	if err != nil {
		return "", err
	}
	return token + s.IdentityParameters(), nil
}

// SignCompactIdentity produces the task Compact Form ("<headerB64>..<sigB64>")
// whose omitted payload is reconstructed by the verifier from the supplied
// raw From/To/Date headers. The signature is computed over the same canonical
// reconstructed payload bytes.
func (s *IdentitySigner) SignCompactIdentity(fromHeader, toHeader, dateHeader string) (string, error) {
	payload, err := ReconstructCompactPayload(fromHeader, toHeader, dateHeader)
	if err != nil {
		return "", err
	}
	token, err := SignCompactDetachedJWS(s.Key, s.ProtectedHeaderJSON(), payload)
	if err != nil {
		return "", err
	}
	return token + s.IdentityParameters(), nil
}

// SignFullyCompactIdentity produces the RFC 8225 §7 "..<sig>" form. Both
// header and payload are omitted; the verifier reconstructs the canonical
// header (from the parameters) and the SIP-derived payload.
func (s *IdentitySigner) SignFullyCompactIdentity(fromHeader, toHeader, dateHeader string) (string, error) {
	payload, err := ReconstructCompactPayload(fromHeader, toHeader, dateHeader)
	if err != nil {
		return "", err
	}
	headerJSON, err := CanonicalJSON(map[string]any{
		"alg": RequiredAlg, "typ": RequiredTyp, "ppt": RequiredPPT, "x5u": s.X5U,
	})
	if err != nil {
		return "", err
	}
	headerB64 := base64URLEncode(headerJSON)
	payloadB64 := base64URLEncode(payload)
	sig, err := SignES256Raw(s.Key, []byte(headerB64+"."+payloadB64))
	if err != nil {
		return "", err
	}
	return ".." + base64URLEncode(sig) + s.IdentityParameters(), nil
}
