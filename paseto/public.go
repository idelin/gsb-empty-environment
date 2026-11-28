package paseto

import (
	"crypto/ed25519"
)

// ed25519SignatureSize is the fixed PASETO v4.public signature length.
const ed25519SignatureSize = ed25519.SignatureSize // 64

// Sign signs message with an Ed25519 private key and returns a serialized
// "v4.public." token. The signed input is exactly
//
//	PAE("v4.public.", message, footer, implicit_assertion)
//
// so the header, payload, footer and implicit assertion are all authenticated.
func Sign(privateKey ed25519.PrivateKey, message []byte, opts *Options) (string, error) {
	if len(privateKey) != ed25519.PrivateKeySize {
		return "", ErrInvalidKey
	}

	footer, err := prepareFooter(opts)
	if err != nil {
		return "", err
	}

	m2 := PAE([][]byte{
		[]byte(headerPublic),
		message,
		footer,
		opts.implicit(),
	})
	signature := ed25519.Sign(privateKey, m2)

	payload := make([]byte, 0, len(message)+ed25519SignatureSize)
	payload = append(payload, message...)
	payload = append(payload, signature...)

	token := headerPublic + base64URLEncode(payload)
	if len(footer) > 0 {
		token += "." + base64URLEncode(footer)
	}
	return token, nil
}

// Verify checks a "v4.public." token and returns the authenticated message.
// The signature is verified against the exact PASETO v4 PAE construction, and
// the payload is required to carry a full 64-byte signature. Any mismatch of
// footer or implicit assertion results in ErrInvalidSignature.
func Verify(publicKey ed25519.PublicKey, token string, opts *Options) ([]byte, error) {
	if len(publicKey) != ed25519.PublicKeySize {
		return nil, ErrInvalidKey
	}

	parsed, err := parseToken(token)
	if err != nil {
		return nil, err
	}
	if parsed.purpose != "public" {
		return nil, ErrUnsupportedPurpose
	}

	// message || signature, with the trailing 64 bytes being the signature.
	if len(parsed.payload) < ed25519SignatureSize {
		return nil, ErrMalformedToken
	}
	message := parsed.payload[:len(parsed.payload)-ed25519SignatureSize]
	signature := parsed.payload[len(parsed.payload)-ed25519SignatureSize:]

	footer := parsed.footer
	if !parsed.hasFooter {
		footer = []byte{}
	}

	if err := requireFooterMatch(footer, opts); err != nil {
		return nil, err
	}
	if err := checkKeyID(publicKey, nil, footer, opts); err != nil {
		return nil, err
	}

	m2 := PAE([][]byte{
		[]byte(headerPublic),
		message,
		footer,
		opts.implicit(),
	})
	if !ed25519.Verify(publicKey, m2, signature) {
		return nil, ErrInvalidSignature
	}

	// Return a copy so callers cannot mutate internal decoded buffers.
	out := make([]byte, len(message))
	copy(out, message)
	return out, nil
}

// prepareFooter validates size and embeds the PASERK kid when requested.
func prepareFooter(opts *Options) ([]byte, error) {
	footer := opts.footer()
	if len(footer) > MaxFooterLength {
		return nil, ErrInvalidFooter
	}
	if opts != nil && opts.KeyID != "" {
		return embedKeyIDJSON(footer, opts.KeyID)
	}
	return footer, nil
}

// requireFooterMatch ensures a caller that supplied a footer receives exactly
// that footer; callers without one must not accept a token carrying a footer.
func requireFooterMatch(footer []byte, opts *Options) error {
	expected := opts.footer()
	if len(expected) == 0 && len(footer) == 0 {
		return nil
	}
	if len(expected) != len(footer) {
		return ErrInvalidFooter
	}
	if subtleConstantTimeCompareBytes(expected, footer) != 1 {
		return ErrInvalidFooter
	}
	return nil
}

// checkKeyID enforces the optional PASERK binding: when the caller supplies an
// expected KeyID, the token footer must carry that exact identifier. The value
// is normally produced via LocalKeyID/PublicKeyID, so a foreign key yields a
// different identifier and fails here.
func checkKeyID(_ ed25519.PublicKey, _ []byte, footer []byte, opts *Options) error {
	if opts == nil || opts.KeyID == "" {
		return nil
	}
	return verifyFooterKeyID(footer, opts.KeyID)
}

func subtleConstantTimeCompareBytes(a, b []byte) int {
	return constantTimeEqual(a, b)
}
