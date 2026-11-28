package federation

import (
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rsa"
	"encoding/base64"
	"errors"
	"fmt"
	"math/big"
	"strings"
)

// PublicJWK converts a standard-library public key into a JWK. The caller may
// add kid, use, or alg metadata if needed.
func PublicJWK(key any) (JWK, error) {
	switch publicKey := key.(type) {
	case *rsa.PublicKey:
		if publicKey == nil || publicKey.N == nil || publicKey.N.Sign() <= 0 || publicKey.E < 1 {
			return JWK{}, errors.New("federation: invalid RSA public key")
		}
		return JWK{
			KeyType:  "RSA",
			Modulus:  encodeJWKInteger(publicKey.N),
			Exponent: encodeJWKInteger(big.NewInt(int64(publicKey.E))),
		}, nil
	case *ecdsa.PublicKey:
		if publicKey == nil || publicKey.Curve == nil || publicKey.X == nil || publicKey.Y == nil ||
			!publicKey.Curve.IsOnCurve(publicKey.X, publicKey.Y) {
			return JWK{}, errors.New("federation: invalid EC public key")
		}
		curve := ""
		switch publicKey.Curve {
		case elliptic.P256():
			curve = "P-256"
		case elliptic.P384():
			curve = "P-384"
		case elliptic.P521():
			curve = "P-521"
		default:
			return JWK{}, errors.New("federation: unsupported EC curve")
		}
		size := (publicKey.Curve.Params().BitSize + 7) / 8
		return JWK{
			KeyType: "EC",
			Curve:   curve,
			X:       base64.RawURLEncoding.EncodeToString(publicKey.X.FillBytes(make([]byte, size))),
			Y:       base64.RawURLEncoding.EncodeToString(publicKey.Y.FillBytes(make([]byte, size))),
		}, nil
	case ed25519.PublicKey:
		if len(publicKey) != ed25519.PublicKeySize {
			return JWK{}, errors.New("federation: invalid Ed25519 public key")
		}
		return JWK{
			KeyType: "OKP",
			Curve:   "Ed25519",
			X:       base64.RawURLEncoding.EncodeToString(publicKey),
		}, nil
	case *ed25519.PublicKey:
		if publicKey == nil {
			return JWK{}, errors.New("federation: invalid Ed25519 public key")
		}
		return PublicJWK(ed25519.PublicKey(*publicKey))
	default:
		return JWK{}, fmt.Errorf("federation: unsupported public key type %T", key)
	}
}

func encodeJWKInteger(value *big.Int) string {
	return base64.RawURLEncoding.EncodeToString(value.Bytes())
}

func jwksCovers(trusted JWKS, published *JWKS) bool {
	if published == nil {
		return false
	}
	for _, required := range published.Keys {
		found := false
		for _, candidate := range trusted.Keys {
			if jwkMaterialKey(required) == jwkMaterialKey(candidate) {
				found = true
				break
			}
		}
		if !found {
			return false
		}
	}
	return true
}

func jwkMaterialKey(key JWK) string {
	return strings.Join([]string{
		key.KeyType,
		key.Curve,
		key.Modulus,
		key.Exponent,
		key.X,
		key.Y,
	}, "\x00")
}
