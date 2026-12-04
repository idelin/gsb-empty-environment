package sts

import (
	"context"
	"crypto"
	"crypto/ecdsa"
	"crypto/hmac"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/sha512"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"hash"
	"math/big"
	"strings"
	"time"
)

// Header is the protected JWT header.
type Header struct {
	Algorithm string `json:"alg"`
	Type      string `json:"typ,omitempty"`
	KeyID     string `json:"kid,omitempty"`
}

// VerifiedToken holds a signature-verified JWT together with its header.
type VerifiedToken struct {
	Header Header
	Claims Claims
	Raw    string
}

var (
	errMalformedToken = errors.New("malformed compact serialization")
	errWeakHMACKey    = errors.New("hmac key must be at least 32 bytes")
)

// VerifyOptions controls signature and claim verification.
type VerifyOptions struct {
	// ExpectedAudience requires the token aud claim to include one of these
	// resource identifiers. When empty, audience presence is still enforced.
	ExpectedAudience []string
	// ClockSkew tolerates small clock differences for exp/nbf checks.
	ClockSkew time.Duration
	// Now overrides the current time, primarily for tests.
	Now func() time.Time
}

// Verify parses a compact JWT, verifies its signature using keys from
// resolver and validates the iss/exp/nbf/aud registered claims.
func Verify(ctx context.Context, token string, resolver KeyResolver, opts VerifyOptions) (*VerifiedToken, error) {
	parts := strings.Split(token, ".")
	if len(parts) != 3 {
		return nil, wrapError(ErrInvalidToken, "token is not a compact JWT", errMalformedToken)
	}
	headerBytes, err := base64.RawURLEncoding.DecodeString(parts[0])
	if err != nil {
		return nil, wrapError(ErrInvalidToken, "invalid header encoding", err)
	}
	var header Header
	if err := json.Unmarshal(headerBytes, &header); err != nil {
		return nil, wrapError(ErrInvalidToken, "invalid header", err)
	}
	if header.Algorithm == "" || strings.EqualFold(header.Algorithm, "none") {
		return nil, stsError(ErrInvalidToken, "alg 'none' is not accepted")
	}

	payloadBytes, err := base64.RawURLEncoding.DecodeString(parts[1])
	if err != nil {
		return nil, wrapError(ErrInvalidToken, "invalid payload encoding", err)
	}
	var claims Claims
	decoder := json.NewDecoder(strings.NewReader(string(payloadBytes)))
	decoder.UseNumber()
	if err := decoder.Decode(&claims); err != nil {
		return nil, wrapError(ErrInvalidToken, "invalid claims", err)
	}

	signature, err := base64.RawURLEncoding.DecodeString(parts[2])
	if err != nil {
		return nil, wrapError(ErrInvalidToken, "invalid signature encoding", err)
	}

	key, err := resolver.ResolveKey(ctx, header.KeyID, header.Algorithm, claims)
	if err != nil {
		return nil, wrapError(ErrInvalidToken, "no usable verification key", err)
	}
	signingInput := parts[0] + "." + parts[1]
	if err := verifySignature(header.Algorithm, key, []byte(signingInput), signature); err != nil {
		return nil, wrapError(ErrInvalidToken, "signature verification failed", err)
	}

	if err := validateClaims(claims, opts); err != nil {
		return nil, err
	}
	return &VerifiedToken{Header: header, Claims: claims, Raw: token}, nil
}

func validateClaims(claims Claims, opts VerifyOptions) error {
	if claims.Issuer == "" {
		return stsError(ErrInvalidToken, "iss claim is required")
	}
	if claims.Subject == "" {
		return stsError(ErrInvalidToken, "sub claim is required")
	}
	if !claims.Expiry.Valid {
		return stsError(ErrInvalidToken, "exp claim is required")
	}
	if len(claims.Audience) == 0 {
		return stsError(ErrInvalidToken, "aud claim is required")
	}
	now := time.Now
	if opts.Now != nil {
		now = opts.Now
	}
	current := now().UTC()
	skew := opts.ClockSkew
	if !current.Before(claims.Expiry.Time.Add(-skew)) {
		return stsError(ErrInvalidToken, "token has expired")
	}
	if claims.NotBefore.Valid && current.Add(skew).Before(claims.NotBefore.Time) {
		return stsError(ErrInvalidToken, "token is not yet valid (nbf)")
	}
	if len(opts.ExpectedAudience) > 0 && !audienceIntersects(claims.Audience, opts.ExpectedAudience) {
		return stsError(ErrInvalidToken, "token audience does not match the expected resource")
	}
	return nil
}

func audienceIntersects(have Audience, want []string) bool {
	for _, candidate := range want {
		if have.Contains(candidate) {
			return true
		}
	}
	return false
}

func verifySignature(alg string, key any, signingInput, signature []byte) error {
	switch family := alg[:2]; family {
	case "RS", "PS":
		publicKey, ok := key.(*rsa.PublicKey)
		if !ok {
			return fmt.Errorf("algorithm %s requires an RSA public key", alg)
		}
		digest, err := hashFor(alg, signingInput)
		if err != nil {
			return err
		}
		if family == "RS" {
			return rsa.VerifyPKCS1v15(publicKey, cryptoHash(alg), digest, signature)
		}
		return rsa.VerifyPSS(publicKey, cryptoHash(alg), digest, signature, &rsa.PSSOptions{SaltLength: rsa.PSSSaltLengthEqualsHash})
	case "ES":
		publicKey, ok := key.(*ecdsa.PublicKey)
		if !ok {
			return fmt.Errorf("algorithm %s requires an ECDSA public key", alg)
		}
		digest, err := hashFor(alg, signingInput)
		if err != nil {
			return err
		}
		curveByteLength := (publicKey.Params().BitSize + 7) / 8
		if len(signature) != 2*curveByteLength {
			return errors.New("invalid ECDSA signature length")
		}
		half := curveByteLength
		r := new(big.Int).SetBytes(signature[:half])
		s := new(big.Int).SetBytes(signature[half:])
		if !ecdsa.Verify(publicKey, digest, r, s) {
			return errors.New("ecdsa verification failed")
		}
		return nil
	case "HS":
		secret, ok := key.([]byte)
		if !ok {
			return fmt.Errorf("algorithm %s requires an HMAC secret", alg)
		}
		if len(secret) < 32 {
			return errWeakHMACKey
		}
		mac, err := hmacFor(alg, secret, signingInput)
		if err != nil {
			return err
		}
		if !hmac.Equal(signature, mac) {
			return errors.New("hmac verification failed")
		}
		return nil
	default:
		return fmt.Errorf("unsupported algorithm %q", alg)
	}
}

func cryptoHash(alg string) crypto.Hash {
	switch alg {
	case "RS256", "PS256", "ES256", "HS256":
		return crypto.SHA256
	case "RS384", "PS384", "ES384", "HS384":
		return crypto.SHA384
	case "RS512", "PS512", "ES512", "HS512":
		return crypto.SHA512
	default:
		return 0
	}
}

func hashFor(alg string, input []byte) ([]byte, error) {
	var hasher hash.Hash
	switch cryptoHash(alg) {
	case crypto.SHA256:
		hasher = sha256.New()
	case crypto.SHA384:
		hasher = sha512.New384()
	case crypto.SHA512:
		hasher = sha512.New()
	default:
		return nil, fmt.Errorf("unsupported algorithm %q", alg)
	}
	hasher.Write(input)
	return hasher.Sum(nil), nil
}

func hmacFor(alg string, secret, input []byte) ([]byte, error) {
	var hasher func() hash.Hash
	switch cryptoHash(alg) {
	case crypto.SHA256:
		hasher = sha256.New
	case crypto.SHA384:
		hasher = sha512.New384
	case crypto.SHA512:
		hasher = sha512.New
	default:
		return nil, fmt.Errorf("unsupported algorithm %q", alg)
	}
	mac := hmac.New(hasher, secret)
	mac.Write(input)
	return mac.Sum(nil), nil
}

// Signer signs JWTs produced by the STS.
type Signer interface {
	Algorithm() string
	KeyID() string
	Sign(input []byte) ([]byte, error)
}

// RSASigner implements PKCS#1 v1.5 RSA signing (RS256/RS384/RS512).
type RSASigner struct {
	PrivateKey *rsa.PrivateKey
	Alg        string
	Kid        string
}

func (s RSASigner) Algorithm() string { return s.Alg }
func (s RSASigner) KeyID() string     { return s.Kid }

func (s RSASigner) Sign(input []byte) ([]byte, error) {
	digest, err := hashFor(s.Alg, input)
	if err != nil {
		return nil, err
	}
	return rsa.SignPKCS1v15(rand.Reader, s.PrivateKey, cryptoHash(s.Alg), digest)
}

// ECDSASigner implements ECDSA signing (ES256/ES384/ES512).
type ECDSASigner struct {
	PrivateKey *ecdsa.PrivateKey
	Alg        string
	Kid        string
}

func (s ECDSASigner) Algorithm() string { return s.Alg }
func (s ECDSASigner) KeyID() string     { return s.Kid }

func (s ECDSASigner) Sign(input []byte) ([]byte, error) {
	digest, err := hashFor(s.Alg, input)
	if err != nil {
		return nil, err
	}
	r, sValue, err := ecdsa.Sign(rand.Reader, s.PrivateKey, digest)
	if err != nil {
		return nil, err
	}
	curveByteLength := (s.PrivateKey.Params().BitSize + 7) / 8
	signature := make([]byte, 2*curveByteLength)
	r.FillBytes(signature[:curveByteLength])
	sValue.FillBytes(signature[curveByteLength:])
	return signature, nil
}

// HMACSigner implements symmetric JWT signing (HS256/HS384/HS512).
type HMACSigner struct {
	Secret []byte
	Alg    string
	Kid    string
}

func (s HMACSigner) Algorithm() string { return s.Alg }
func (s HMACSigner) KeyID() string     { return s.Kid }

func (s HMACSigner) Sign(input []byte) ([]byte, error) {
	if len(s.Secret) < 32 {
		return nil, errWeakHMACKey
	}
	return hmacFor(s.Alg, s.Secret, input)
}

// Issue builds and signs a compact JWT from claims.
func Issue(signer Signer, claims Claims) (string, error) {
	header := Header{Algorithm: signer.Algorithm(), Type: "JWT", KeyID: signer.KeyID()}
	headerBytes, err := json.Marshal(header)
	if err != nil {
		return "", err
	}
	payloadBytes, err := json.Marshal(claims)
	if err != nil {
		return "", err
	}
	encoder := base64.RawURLEncoding
	signingInput := encoder.EncodeToString(headerBytes) + "." + encoder.EncodeToString(payloadBytes)
	signature, err := signer.Sign([]byte(signingInput))
	if err != nil {
		return "", err
	}
	return signingInput + "." + encoder.EncodeToString(signature), nil
}

// KeyResolver locates verification keys for an incoming JWT. The key kind
// must match the token algorithm: *rsa.PublicKey, *ecdsa.PublicKey or []byte.
type KeyResolver interface {
	ResolveKey(ctx context.Context, keyID, alg string, claims Claims) (any, error)
}

// StaticKeyResolver is an in-memory KeyResolver keyed by kid and issuer.
type StaticKeyResolver struct {
	byKid    map[string]any
	byIssuer map[string]any
	fallback any
}

// NewStaticKeyResolver creates an empty static resolver.
func NewStaticKeyResolver() *StaticKeyResolver {
	return &StaticKeyResolver{byKid: map[string]any{}, byIssuer: map[string]any{}}
}

// RegisterKey binds key to keyID.
func (r *StaticKeyResolver) RegisterKey(keyID string, key any) {
	r.byKid[keyID] = key
}

// RegisterIssuerKey binds key to every token issued by issuer.
func (r *StaticKeyResolver) RegisterIssuerKey(issuer string, key any) {
	r.byIssuer[issuer] = key
}

// SetFallbackKey registers a key used when no kid/issuer match exists.
func (r *StaticKeyResolver) SetFallbackKey(key any) {
	r.fallback = key
}

// ResolveKey implements KeyResolver.
func (r *StaticKeyResolver) ResolveKey(_ context.Context, keyID, _ string, claims Claims) (any, error) {
	if keyID != "" {
		if key, ok := r.byKid[keyID]; ok {
			return key, nil
		}
	}
	if key, ok := r.byIssuer[claims.Issuer]; ok {
		return key, nil
	}
	if r.fallback != nil {
		return r.fallback, nil
	}
	return nil, fmt.Errorf("no key registered for kid %q issuer %q", keyID, claims.Issuer)
}
