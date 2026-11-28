package federation

import (
	"bytes"
	"crypto"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/sha512"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math/big"
	"strings"
	"time"
)

const entityStatementType = "entity-statement+jwt"

// ParseEntityStatement parses and structurally validates an entity statement
// JWT. It does not trust or verify the signature; use ResolveTrustChain or
// VerifySignature with an already trusted JWKS.
func ParseEntityStatement(token string) (*ParsedStatement, error) {
	parts := strings.Split(token, ".")
	if len(parts) != 3 || parts[0] == "" || parts[1] == "" || parts[2] == "" {
		return nil, fmt.Errorf("%w: expected three non-empty JWT segments", ErrInvalidToken)
	}

	headerBytes, err := decodeBase64URL(parts[0])
	if err != nil {
		return nil, fmt.Errorf("%w: malformed protected header: %v", ErrInvalidToken, err)
	}
	payloadBytes, err := decodeBase64URL(parts[1])
	if err != nil {
		return nil, fmt.Errorf("%w: malformed payload: %v", ErrInvalidToken, err)
	}
	signature, err := decodeBase64URL(parts[2])
	if err != nil {
		return nil, fmt.Errorf("%w: malformed signature: %v", ErrInvalidToken, err)
	}

	var header JWTHeader
	if err := decodeSingleJSONObject(headerBytes, &header); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidHeader, err)
	}
	if header.Type != entityStatementType {
		return nil, fmt.Errorf("%w: typ must be %q", ErrInvalidHeader, entityStatementType)
	}
	if header.Algorithm == "" {
		return nil, fmt.Errorf("%w: alg is required", ErrInvalidHeader)
	}
	if header.Algorithm == "none" {
		return nil, fmt.Errorf("%w: alg %q is forbidden", ErrInvalidHeader, header.Algorithm)
	}
	if len(header.Critical) != 0 {
		return nil, fmt.Errorf("%w: unsupported critical header parameters", ErrInvalidHeader)
	}
	if header.B64 != nil && !*header.B64 {
		return nil, fmt.Errorf("%w: unencoded JWT payloads are unsupported", ErrInvalidHeader)
	}
	if _, err := hashForAlgorithm(header.Algorithm); err != nil {
		return nil, err
	}

	var raw struct {
		Issuer         string         `json:"iss"`
		Subject        string         `json:"sub"`
		IssuedAt       *int64         `json:"iat"`
		ExpiresAt      *int64         `json:"exp"`
		JWKS           *JWKS          `json:"jwks"`
		AuthorityHints []string       `json:"authority_hints"`
		Metadata       map[string]any `json:"metadata"`
		MetadataPolicy map[string]any `json:"metadata_policy"`
		Constraints    *Constraints   `json:"constraints"`
	}
	if err := decodeJSON(payloadBytes, &raw); err != nil {
		return nil, fmt.Errorf("%w: malformed payload: %v", ErrInvalidToken, err)
	}
	if raw.Issuer == "" || raw.Subject == "" {
		return nil, fmt.Errorf("%w: iss and sub are required", ErrInvalidToken)
	}
	if raw.IssuedAt == nil || raw.ExpiresAt == nil {
		return nil, fmt.Errorf("%w: iat and exp are required", ErrInvalidToken)
	}
	if raw.JWKS == nil || len(raw.JWKS.Keys) == 0 {
		return nil, fmt.Errorf("%w: jwks with at least one key is required", ErrInvalidToken)
	}
	if raw.Issuer != raw.Subject {
		// A Subordinate Statement carries the subject's new keys. The check is
		// intentionally explicit here to make the security-sensitive role clear.
		if len(raw.JWKS.Keys) == 0 {
			return nil, fmt.Errorf("%w: subordinate statement must publish subject jwks", ErrInvalidToken)
		}
	}
	if raw.Constraints != nil {
		if raw.Constraints.MaxPathLength != nil && *raw.Constraints.MaxPathLength < 0 {
			return nil, fmt.Errorf("%w: max_path_length cannot be negative", ErrInvalidToken)
		}
		if raw.Constraints.NamingConstraints != nil {
			for _, value := range raw.Constraints.NamingConstraints.Permitted {
				if strings.TrimSpace(value) == "" {
					return nil, fmt.Errorf("%w: empty permitted naming constraint", ErrInvalidToken)
				}
			}
			for _, value := range raw.Constraints.NamingConstraints.Excluded {
				if strings.TrimSpace(value) == "" {
					return nil, fmt.Errorf("%w: empty excluded naming constraint", ErrInvalidToken)
				}
			}
		}
	}

	claims := &EntityStatement{
		Issuer:         raw.Issuer,
		Subject:        raw.Subject,
		IssuedAt:       *raw.IssuedAt,
		ExpiresAt:      *raw.ExpiresAt,
		JWKS:           raw.JWKS,
		AuthorityHints: append([]string(nil), raw.AuthorityHints...),
		Metadata:       raw.Metadata,
		MetadataPolicy: raw.MetadataPolicy,
		Constraints:    raw.Constraints,
	}
	return &ParsedStatement{
		Token:     token,
		Header:    header,
		Claims:    claims,
		payload:   payloadBytes,
		signedIn:  []byte(parts[0] + "." + parts[1]),
		signature: signature,
	}, nil
}

// ParseEntityStatements parses a collection of entity statement JWTs.
func ParseEntityStatements(tokens []string) ([]*ParsedStatement, error) {
	statements := make([]*ParsedStatement, 0, len(tokens))
	for i, token := range tokens {
		statement, err := ParseEntityStatement(token)
		if err != nil {
			return nil, fmt.Errorf("statement %d: %w", i, err)
		}
		statements = append(statements, statement)
	}
	return statements, nil
}

// VerifyEntityStatement parses a statement and verifies it against a trusted
// key set. Trust chain validation should normally be done with ResolveTrustChain
// so that key endorsement and policy constraints are also checked.
func VerifyEntityStatement(token string, jwks *JWKS) (*EntityStatement, error) {
	statement, err := ParseEntityStatement(token)
	if err != nil {
		return nil, err
	}
	if err := statement.VerifySignature(jwks); err != nil {
		return nil, err
	}
	return statement.Claims, nil
}

// ParseAndVerifyEntityStatement is an explicit alias for
// VerifyEntityStatement.
func ParseAndVerifyEntityStatement(token string, jwks *JWKS) (*EntityStatement, error) {
	return VerifyEntityStatement(token, jwks)
}

// VerifySignature verifies the statement using keys from jwks.
func (s *ParsedStatement) VerifySignature(jwks *JWKS) error {
	if s == nil {
		return errors.New("federation: nil statement")
	}
	return VerifyJWTSignature(s.signedIn, s.signature, s.Header, jwks)
}

// ValidateTimes checks the statement's iat and exp against now.
func (s *ParsedStatement) ValidateTimes(now time.Time, skew time.Duration) error {
	if s == nil {
		return errors.New("federation: nil statement")
	}
	return validateStatementTime(s, now, skew)
}

// VerifyJWTSignature verifies a compact JWS signature against a JWKS.
func VerifyJWTSignature(signingInput, signature []byte, header JWTHeader, jwks *JWKS) error {
	if jwks == nil || len(jwks.Keys) == 0 {
		return fmt.Errorf("%w: empty JWKS", ErrUntrustedKey)
	}
	hash, err := hashForAlgorithm(header.Algorithm)
	if err != nil {
		return err
	}

	candidates := 0
	var lastErr error
	for _, jwk := range jwks.Keys {
		if jwk.Use != "" && jwk.Use != "sig" {
			continue
		}
		if jwk.Algorithm != "" && jwk.Algorithm != header.Algorithm {
			continue
		}
		if header.KeyID != "" && jwk.KeyID != header.KeyID {
			continue
		}
		candidates++
		key, err := jwk.publicKey()
		if err != nil {
			lastErr = err
			continue
		}
		if err := verifyWithKey(key, header.Algorithm, hash, signingInput, signature); err != nil {
			lastErr = err
			continue
		}
		return nil
	}
	if candidates == 0 {
		return fmt.Errorf("%w: no key matches alg or kid", ErrUntrustedKey)
	}
	if lastErr != nil {
		return fmt.Errorf("%w: %v", ErrInvalidSignature, lastErr)
	}
	return fmt.Errorf("%w", ErrInvalidSignature)
}

func verifyWithKey(key any, algorithm string, hash crypto.Hash, signingInput, signature []byte) error {
	switch algorithm {
	case "RS256", "RS384", "RS512":
		publicKey, ok := key.(*rsa.PublicKey)
		if !ok {
			return fmt.Errorf("algorithm %s requires an RSA key", algorithm)
		}
		digest := digestFor(hash, signingInput)
		if err := rsa.VerifyPKCS1v15(publicKey, hash, digest, signature); err != nil {
			return err
		}
		return nil
	case "PS256", "PS384", "PS512":
		publicKey, ok := key.(*rsa.PublicKey)
		if !ok {
			return fmt.Errorf("algorithm %s requires an RSA key", algorithm)
		}
		digest := digestFor(hash, signingInput)
		options := &rsa.PSSOptions{SaltLength: rsa.PSSSaltLengthEqualsHash, Hash: hash}
		if err := rsa.VerifyPSS(publicKey, hash, digest, signature, options); err != nil {
			return err
		}
		return nil
	case "ES256", "ES384", "ES512":
		publicKey, ok := key.(*ecdsa.PublicKey)
		if !ok {
			return fmt.Errorf("algorithm %s requires an EC key", algorithm)
		}
		if !curveMatchesAlgorithm(publicKey.Curve, algorithm) {
			return fmt.Errorf("algorithm %s does not match EC curve", algorithm)
		}
		octets := (publicKey.Curve.Params().BitSize + 7) / 8
		if len(signature) != 2*octets {
			return fmt.Errorf("invalid ECDSA signature length")
		}
		r := new(big.Int).SetBytes(signature[:octets])
		s := new(big.Int).SetBytes(signature[octets:])
		if r.Sign() <= 0 || s.Sign() <= 0 {
			return errors.New("invalid ECDSA signature values")
		}
		digest := digestFor(hash, signingInput)
		if !ecdsa.Verify(publicKey, digest, r, s) {
			return errors.New("ECDSA verification failed")
		}
		return nil
	case "EdDSA":
		publicKey, ok := key.(ed25519.PublicKey)
		if !ok {
			return fmt.Errorf("algorithm EdDSA requires an Ed25519 key")
		}
		if !ed25519.Verify(publicKey, signingInput, signature) {
			return errors.New("Ed25519 verification failed")
		}
		return nil
	default:
		return fmt.Errorf("%w: %s", ErrUnsupportedAlgorithm, algorithm)
	}
}

func hashForAlgorithm(algorithm string) (crypto.Hash, error) {
	switch algorithm {
	case "RS256", "PS256", "ES256":
		return crypto.SHA256, nil
	case "RS384", "PS384", "ES384":
		return crypto.SHA384, nil
	case "RS512", "PS512", "ES512":
		return crypto.SHA512, nil
	case "EdDSA":
		return 0, nil
	default:
		return 0, fmt.Errorf("%w: %s", ErrUnsupportedAlgorithm, algorithm)
	}
}

func digestFor(hash crypto.Hash, input []byte) []byte {
	switch hash {
	case crypto.SHA256:
		sum := sha256.Sum256(input)
		return sum[:]
	case crypto.SHA384:
		sum := sha512.Sum384(input)
		return sum[:]
	case crypto.SHA512:
		sum := sha512.Sum512(input)
		return sum[:]
	default:
		return nil
	}
}

func curveMatchesAlgorithm(curve elliptic.Curve, algorithm string) bool {
	switch algorithm {
	case "ES256":
		return curve == elliptic.P256()
	case "ES384":
		return curve == elliptic.P384()
	case "ES512":
		return curve == elliptic.P521()
	default:
		return false
	}
}

func (jwk JWK) publicKey() (any, error) {
	switch jwk.KeyType {
	case "RSA":
		modulus, err := decodeJWKInteger(jwk.Modulus)
		if err != nil || modulus.Sign() <= 0 {
			return nil, errors.New("invalid RSA modulus")
		}
		exponent, err := decodeJWKInteger(jwk.Exponent)
		if err != nil {
			return nil, errors.New("invalid RSA exponent")
		}
		if !exponent.IsInt64() {
			return nil, errors.New("RSA exponent is too large")
		}
		e := exponent.Int64()
		if e < 3 || e > int64(^uint(0)>>1) || e%2 == 0 {
			return nil, errors.New("invalid RSA exponent")
		}
		return &rsa.PublicKey{N: modulus, E: int(e)}, nil
	case "EC":
		var curve elliptic.Curve
		switch jwk.Curve {
		case "P-256":
			curve = elliptic.P256()
		case "P-384":
			curve = elliptic.P384()
		case "P-521":
			curve = elliptic.P521()
		default:
			return nil, fmt.Errorf("unsupported EC curve %q", jwk.Curve)
		}
		x, err := decodeJWKInteger(jwk.X)
		if err != nil {
			return nil, errors.New("invalid EC x coordinate")
		}
		y, err := decodeJWKInteger(jwk.Y)
		if err != nil {
			return nil, errors.New("invalid EC y coordinate")
		}
		if x.Sign() < 0 || y.Sign() < 0 || !curve.IsOnCurve(x, y) {
			return nil, errors.New("EC point is not on the curve")
		}
		return &ecdsa.PublicKey{Curve: curve, X: x, Y: y}, nil
	case "OKP":
		if jwk.Curve != "Ed25519" {
			return nil, fmt.Errorf("unsupported OKP curve %q", jwk.Curve)
		}
		raw, err := decodeBase64URL(jwk.X)
		if err != nil {
			return nil, errors.New("invalid Ed25519 public key")
		}
		if len(raw) != ed25519.PublicKeySize {
			return nil, errors.New("invalid Ed25519 public key length")
		}
		return ed25519.PublicKey(append([]byte(nil), raw...)), nil
	default:
		return nil, fmt.Errorf("unsupported JWK key type %q", jwk.KeyType)
	}
}

func decodeJWKInteger(value string) (*big.Int, error) {
	raw, err := decodeBase64URL(value)
	if err != nil {
		return nil, err
	}
	if len(raw) == 0 {
		return nil, errors.New("empty integer")
	}
	return new(big.Int).SetBytes(raw), nil
}

func decodeBase64URL(value string) ([]byte, error) {
	if strings.Contains(value, "=") {
		return nil, errors.New("base64url padding is not permitted")
	}
	return base64.RawURLEncoding.DecodeString(value)
}

func decodeSingleJSONObject(data []byte, target any) error {
	if err := decodeJSON(data, target); err != nil {
		return err
	}
	var object map[string]json.RawMessage
	if err := json.Unmarshal(data, &object); err != nil {
		return errors.New("expected a JSON object")
	}
	if object == nil {
		return errors.New("expected a JSON object")
	}
	return nil
}

func decodeJSON(data []byte, target any) error {
	decoder := json.NewDecoder(bytes.NewReader(data))
	decoder.UseNumber()
	if err := decoder.Decode(target); err != nil {
		return err
	}
	var extra any
	if err := decoder.Decode(&extra); !errors.Is(err, io.EOF) {
		if err == nil {
			return errors.New("unexpected trailing JSON value")
		}
		return err
	}
	return nil
}
