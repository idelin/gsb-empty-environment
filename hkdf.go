package tls13

import (
	"crypto/hmac"
	"fmt"
	"hash"
)

// HKDFExtract implements HKDF-Extract (RFC 5869).
func HKDFExtract(hashFunc func() hash.Hash, salt, ikm []byte) []byte {
	mac := hmac.New(hashFunc, salt)
	_, _ = mac.Write(ikm)
	return mac.Sum(nil)
}

// HKDFExpand implements HKDF-Expand (RFC 5869).
func HKDFExpand(hashFunc func() hash.Hash, prk, info []byte, length int) ([]byte, error) {
	if hashFunc == nil {
		return nil, ErrInvalidCipherSuite
	}
	h := hashFunc()
	hashLen := h.Size()
	if length < 0 {
		return nil, fmt.Errorf("%w: negative HKDF output length", ErrInvalidLength)
	}
	if length > 255*hashLen {
		return nil, fmt.Errorf("%w: HKDF output length %d exceeds 255*Hash.length", ErrInvalidLength, length)
	}
	out := make([]byte, 0, length)
	var block []byte
	for counter := byte(1); len(out) < length; counter++ {
		mac := hmac.New(hashFunc, prk)
		_, _ = mac.Write(block)
		_, _ = mac.Write(info)
		_, _ = mac.Write([]byte{counter})
		block = mac.Sum(nil)
		out = append(out, block...)
	}
	return out[:length], nil
}

// EncodeHkdfLabel returns the exact HkdfLabel structure used by
// HKDF-Expand-Label (RFC 8446, Section 7.1):
//
//	uint16 length;
//	opaque label<7..255> = "tls13 " + Label;
//	opaque context<0..255> = Context;
func EncodeHkdfLabel(length int, label string, context []byte) ([]byte, error) {
	if length < 0 || length > 0xffff {
		return nil, fmt.Errorf("%w: HkdfLabel length %d", ErrInvalidLength, length)
	}
	fullLabel := "tls13 " + label
	if len(fullLabel) > 255 {
		return nil, fmt.Errorf("%w: HkdfLabel label is %d bytes", ErrInvalidLength, len(fullLabel))
	}
	if len(context) > 255 {
		return nil, fmt.Errorf("%w: HkdfLabel context is %d bytes", ErrInvalidLength, len(context))
	}
	out := make([]byte, 0, 2+1+len(fullLabel)+1+len(context))
	out = append(out, byte(length>>8), byte(length))
	out = append(out, byte(len(fullLabel)))
	out = append(out, fullLabel...)
	out = append(out, byte(len(context)))
	out = append(out, context...)
	return out, nil
}

// HKDFExpandLabel implements HKDF-Expand-Label.
func HKDFExpandLabel(hashFunc func() hash.Hash, secret []byte, label string, context []byte, length int) ([]byte, error) {
	info, err := EncodeHkdfLabel(length, label, context)
	if err != nil {
		return nil, err
	}
	return HKDFExpand(hashFunc, secret, info, length)
}

// ExpandLabel is the CipherSuite-bound form of HKDF-Expand-Label.
func ExpandLabel(suite CipherSuite, secret []byte, label string, context []byte, length int) ([]byte, error) {
	h := suite.Hash()
	if h == nil {
		return nil, ErrInvalidCipherSuite
	}
	return HKDFExpandLabel(h, secret, label, context, length)
}

// DeriveSecret implements Derive-Secret(Secret, Label, Messages), where
// transcriptHash is Transcript-Hash(Messages).
func DeriveSecret(suite CipherSuite, secret []byte, label string, transcriptHash []byte) ([]byte, error) {
	if len(transcriptHash) != suite.HashSize() {
		return nil, fmt.Errorf("%w: transcript hash is %d bytes, want %d", ErrInvalidLength, len(transcriptHash), suite.HashSize())
	}
	return ExpandLabel(suite, secret, label, transcriptHash, suite.HashSize())
}
