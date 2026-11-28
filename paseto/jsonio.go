package paseto

import "crypto/ed25519"

// SignClaims marshals claims into a depth-limited JSON payload and signs it
// as a v4.public token.
func SignClaims(privateKey ed25519.PrivateKey, claims *Claims, opts *Options) (string, error) {
	payload, err := marshalClaims(claims)
	if err != nil {
		return "", err
	}
	return Sign(privateKey, payload, opts)
}

// VerifyClaims verifies a v4.public token, parses its JSON claims and applies
// the registered-claim checks plus the implicit assertion bound via opts.
func VerifyClaims(publicKey ed25519.PublicKey, token string, expected ExpectedClaims, opts *Options) (*Claims, error) {
	payload, err := Verify(publicKey, token, opts)
	if err != nil {
		return nil, err
	}
	claims := &Claims{}
	if err := decodeJSONClaims(payload, claims); err != nil {
		return nil, err
	}
	if err := claims.Validate(expected); err != nil {
		return nil, err
	}
	return claims, nil
}

// EncryptClaims marshals claims and seals them as a v4.local token.
func EncryptClaims(symmetricKey []byte, claims *Claims, opts *Options) (string, error) {
	payload, err := marshalClaims(claims)
	if err != nil {
		return "", err
	}
	return Encrypt(symmetricKey, payload, opts)
}

// DecryptClaims opens a v4.local token and validates the parsed claims.
func DecryptClaims(symmetricKey []byte, token string, expected ExpectedClaims, opts *Options) (*Claims, error) {
	payload, err := Decrypt(symmetricKey, []byte(token), opts)
	if err != nil {
		return nil, err
	}
	claims := &Claims{}
	if err := decodeJSONClaims(payload, claims); err != nil {
		return nil, err
	}
	if err := claims.Validate(expected); err != nil {
		return nil, err
	}
	return claims, nil
}

func marshalClaims(claims *Claims) ([]byte, error) {
	if claims == nil {
		return nil, ErrMalformedToken
	}
	data, err := claims.MarshalJSON()
	if err != nil {
		return nil, ErrMalformedToken
	}
	if err := checkJSONDepth(data); err != nil {
		return nil, err
	}
	return data, nil
}

// GenerateEd25519Key creates a fresh Ed25519 key pair for v4.public.
func GenerateEd25519Key() (ed25519.PublicKey, ed25519.PrivateKey, error) {
	return ed25519.GenerateKey(nil)
}

// GenerateLocalKey creates a fresh 32-byte key for v4.local.
func GenerateLocalKey() ([]byte, error) {
	key := make([]byte, v4LocalKeySize)
	if _, err := readRandom(key); err != nil {
		return nil, err
	}
	return key, nil
}
