package paseto

import (
	"crypto/rand"
)

const (
	// v4LocalKeySize is the required symmetric key length in bytes.
	v4LocalKeySize = 32
	// v4LocalNonceSize is the required random nonce length in bytes.
	v4LocalNonceSize = 32
	// xChaChaNonceSize is the derived 24-byte XChaCha20 nonce length.
	xChaChaNonceSize = 24
	// authTagSize is the BLAKE2b-256 tag length.
	authTagSize = 32
)

// Encrypt seals plaintext with a 32-byte symmetric key into a "v4.local."
// token following PASETO v4.local exactly:
//
//	tmp = BLAKE2b-MAC(key=K, msg = nonce || PAE(header, empty, empty, empty))
//	Ek  = tmp[0:32]      n2 = tmp[32:56]
//	Ak  = BLAKE2b-256-MAC(key=K, msg = Ek)
//	c   = XChaCha20(key=Ek, nonce=n2, msg=plaintext)
//	t   = BLAKE2b-256-MAC(key=Ak, msg=PAE(header, nonce, c, footer, implicit))
func Encrypt(symmetricKey, plaintext []byte, opts *Options) (string, error) {
	if len(symmetricKey) != v4LocalKeySize {
		return "", ErrInvalidKey
	}

	footer, err := prepareFooter(opts)
	if err != nil {
		return "", err
	}

	nonce := make([]byte, v4LocalNonceSize)
	if opts != nil && len(opts.nonce) > 0 {
		if len(opts.nonce) != v4LocalNonceSize {
			return "", ErrMalformedToken
		}
		copy(nonce, opts.nonce)
	} else {
		if _, err := rand.Read(nonce); err != nil {
			return "", err
		}
	}

	ciphertext, tag, err := sealV4Local(symmetricKey, nonce, plaintext, footer, opts.implicit())
	if err != nil {
		return "", err
	}

	payload := make([]byte, 0, v4LocalNonceSize+len(ciphertext)+authTagSize)
	payload = append(payload, nonce...)
	payload = append(payload, ciphertext...)
	payload = append(payload, tag...)

	token := headerLocal + base64URLEncode(payload)
	if len(footer) > 0 {
		token += "." + base64URLEncode(footer)
	}
	return token, nil
}

// Decrypt opens a "v4.local." token. The BLAKE2b-256 tag is verified in
// constant time before XChaCha20 ever runs, so an attacker cannot obtain a
// ciphertext/decryption oracle through malformed tags.
func Decrypt(symmetricKey, token []byte, opts *Options) ([]byte, error) {
	if len(symmetricKey) != v4LocalKeySize {
		return nil, ErrInvalidKey
	}

	parsed, err := parseToken(string(token))
	if err != nil {
		return nil, err
	}
	if parsed.purpose != "local" {
		return nil, ErrUnsupportedPurpose
	}

	// nonce (32) || ciphertext || tag (32); ciphertext may be empty.
	minLen := v4LocalNonceSize + authTagSize
	if len(parsed.payload) < minLen {
		return nil, ErrMalformedToken
	}
	nonce := parsed.payload[:v4LocalNonceSize]
	tag := parsed.payload[len(parsed.payload)-authTagSize:]
	ciphertext := parsed.payload[v4LocalNonceSize : len(parsed.payload)-authTagSize]

	footer := parsed.footer
	if !parsed.hasFooter {
		footer = []byte{}
	}
	if err := requireFooterMatch(footer, opts); err != nil {
		return nil, err
	}
	if err := checkKeyID(nil, symmetricKey, footer, opts); err != nil {
		return nil, err
	}

	ek, n2, ak, err := deriveV4Local(symmetricKey, nonce)
	if err != nil {
		return nil, err
	}

	expectedTag := blake2bMAC256(ak, PAE([][]byte{
		[]byte(headerLocal),
		nonce,
		ciphertext,
		footer,
		opts.implicit(),
	}))
	if !equalMAC(expectedTag, tag) {
		// Fail closed before touching the ciphertext.
		return nil, ErrInvalidTag
	}

	var key [32]byte
	copy(key[:], ek)
	var nonce24 [24]byte
	copy(nonce24[:], n2)
	plaintext := make([]byte, len(ciphertext))
	if err := xChaCha20XOR(plaintext, ciphertext, key, nonce24); err != nil {
		return nil, err
	}
	return plaintext, nil
}

// deriveV4Local implements the BLAKE2b domain-separated key schedule.
func deriveV4Local(key, nonce []byte) (ek, n2, ak []byte, err error) {
	// The PAE prefix binds the v4.local header and the fixed four-piece shape.
	macInput := append(append([]byte{}, nonce...), PAE([][]byte{
		[]byte(headerLocal),
		{},
		{},
		{},
	})...)
	tmp := blake2bMAC512(key, macInput)

	ek = make([]byte, 32)
	n2 = make([]byte, xChaChaNonceSize)
	copy(ek, tmp[:32])
	copy(n2, tmp[32:56])

	// Ak = BLAKE2b-256-MAC(K, Ek), independent of the nonce.
	ak = blake2bMAC256(key, ek)
	return ek, n2, ak, nil
}

// sealV4Local shares the exact key schedule and tag computation with Decrypt.
func sealV4Local(key, nonce, plaintext, footer, implicit []byte) (ciphertext, tag []byte, err error) {
	ek, n2, ak, err := deriveV4Local(key, nonce)
	if err != nil {
		return nil, nil, err
	}

	var chachaKey [32]byte
	copy(chachaKey[:], ek)
	var chachaNonce [24]byte
	copy(chachaNonce[:], n2)

	ciphertext = make([]byte, len(plaintext))
	if err := xChaCha20XOR(ciphertext, plaintext, chachaKey, chachaNonce); err != nil {
		return nil, nil, err
	}

	tag = blake2bMAC256(ak, PAE([][]byte{
		[]byte(headerLocal),
		nonce,
		ciphertext,
		footer,
		implicit,
	}))
	return ciphertext, tag, nil
}
