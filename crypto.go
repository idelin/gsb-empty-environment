package gdoi

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"fmt"
	"math/big"
)

// SignGROUPKEYBytes signs data as required by RFC 6407: SHA-256 over the
// literal "rekey" prefix followed by the signed message octets.
func SignGROUPKEYBytes(priv *ecdsa.PrivateKey, data []byte) ([]byte, error) {
	if priv == nil || priv.Curve != elliptic.P256() {
		return nil, fmt.Errorf("%w: signing key is not ECDSA-P256", ErrUnsupported)
	}
	digest := groupKeyDigest(data)
	return ecdsa.SignASN1(rand.Reader, priv, digest)
}

func groupKeyDigest(data []byte) []byte {
	h := sha256.New()
	h.Write([]byte(rekeyDomain))
	h.Write(data)
	return h.Sum(nil)
}

func verifyGROUPKEYSignature(pub *ecdsa.PublicKey, data, signature []byte, sigType uint8) error {
	if pub == nil || pub.Curve != elliptic.P256() {
		return wrap(ErrUnsupported, "trusted GCKS key is not ECDSA-P256")
	}
	if sigType != SIGAlgECDSA256 && sigType != SIGAlgECDSS {
		return wrap(ErrUnsupported, "signature algorithm %d is not ECDSA-P256", sigType)
	}
	digest := groupKeyDigest(data)
	if ecdsa.VerifyASN1(pub, digest, signature) {
		return nil
	}
	// RFC 6407 uses ASN.1 DER. Raw r||s is accepted for profiles that carry
	// fixed-width P-256 signatures.
	if len(signature) == 64 {
		r := new(big.Int).SetBytes(signature[:32])
		s := new(big.Int).SetBytes(signature[32:])
		if ecdsa.Verify(pub, digest, r, s) {
			return nil
		}
	}
	return ErrBadSignature
}

func verifySignatureNoPrefix(pub *ecdsa.PublicKey, data, signature []byte, sigType uint8) error {
	if pub == nil || pub.Curve != elliptic.P256() {
		return wrap(ErrUnsupported, "trusted GCKS key is not ECDSA-P256")
	}
	if sigType != SIGAlgECDSA256 && sigType != SIGAlgECDSS {
		return wrap(ErrUnsupported, "signature algorithm %d is not ECDSA-P256", sigType)
	}
	digest := sha256.Sum256(data)
	if ecdsa.VerifyASN1(pub, digest[:], signature) {
		return nil
	}
	if len(signature) == 64 {
		r := new(big.Int).SetBytes(signature[:32])
		s := new(big.Int).SetBytes(signature[32:])
		if ecdsa.Verify(pub, digest[:], r, s) {
			return nil
		}
	}
	return ErrBadSignature
}

// VerifySignature verifies a parsed SIG payload over the message prefix.
func VerifySignature(pub *ecdsa.PublicKey, signedBytes, signature []byte, sigType uint8) error {
	return verifyGROUPKEYSignature(pub, signedBytes, signature, sigType)
}

// ComputeSymmetricTag returns HMAC-SHA-256(KEK, prefix). TheKEK integrity key
// is used when present; otherwise the encryption key is used.
func ComputeSymmetricTag(kek *KeyEncryptionKey, prefix []byte) ([]byte, error) {
	if kek == nil || len(kek.hmacKey()) == 0 {
		return nil, ErrKEKUnavailable
	}
	mac := hmac.New(sha256.New, kek.hmacKey())
	_, _ = mac.Write(prefix)
	return mac.Sum(nil), nil
}

func verifySymmetricTag(kek *KeyEncryptionKey, prefix, tag []byte) error {
	want, err := ComputeSymmetricTag(kek, prefix)
	if err != nil {
		return err
	}
	if len(tag) != len(want) || !hmac.Equal(tag, want) {
		return ErrIntegrity
	}
	return nil
}

// EncryptKD builds an AES-GCM protected KD payload. A 16-byte key selects
// AES-128-GCM and a 32-byte key selects AES-256-GCM. The plaintext is the RFC
// 6407 KD body; the generic KD payload wraps a self-describing envelope.
func EncryptKD(kd *KeyDownload, key []byte) (Payload, error) {
	if kd == nil || kd.Encrypted || len(kd.Packets) > 0xffff {
		return Payload{}, wrap(ErrMalformed, "invalid KD for encryption")
	}
	var mode byte
	switch len(key) {
	case 16:
		mode = kdEncryptAES128GCM
	case 32:
		mode = kdEncryptAES256GCM
	default:
		return Payload{}, wrap(ErrUnsupported, "KD encryption key must be 16 or 32 octets")
	}
	plain := encodeKeyDownload(kd)
	block, err := aes.NewCipher(key)
	if err != nil {
		return Payload{}, err
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		return Payload{}, err
	}
	nonce := make([]byte, gcm.NonceSize())
	if _, err := rand.Read(nonce); err != nil {
		return Payload{}, err
	}
	sealed := gcm.Seal(nil, nonce, plain, nil)
	tagLen := gcm.Overhead()
	ciphertext := sealed[:len(sealed)-tagLen]
	tag := sealed[len(sealed)-tagLen:]

	body := make([]byte, 0, kdEnvelopeHeaderLen+len(nonce)+len(ciphertext)+len(tag))
	body = append(body, []byte(kdEnvelopeMagic)...)
	body = append(body, mode, byte(len(nonce)), 0, 0)
	body = append(body, nonce...)
	body = append(body, ciphertext...)
	body = append(body, tag...)
	return Payload{Type: PayloadKD, Body: body}, nil
}

// DecryptKD decrypts the protected KD envelope with the supplied KEK.
func DecryptKD(kd *KeyDownload, kek *KeyEncryptionKey) (*KeyDownload, error) {
	if kd == nil || !kd.Encrypted {
		return kd, nil
	}
	if kek == nil || len(kek.EncryptionKey) == 0 {
		return nil, ErrKEKUnavailable
	}
	if len(kd.Ciphertext) < kdEnvelopeHeaderLen+16 {
		return nil, wrap(ErrMalformed, "truncated KD envelope")
	}
	body := kd.Ciphertext
	if string(body[:len(kdEnvelopeMagic)]) != kdEnvelopeMagic {
		return nil, wrap(ErrMalformed, "bad KD envelope magic")
	}
	mode := body[8]
	nonceLen := int(body[9])
	if nonceLen < 8 || nonceLen > 32 || body[10] != 0 || body[11] != 0 {
		return nil, wrap(ErrMalformed, "bad KD envelope header")
	}
	if len(body) < kdEnvelopeHeaderLen+nonceLen+16 {
		return nil, wrap(ErrMalformed, "truncated KD envelope")
	}
	switch mode {
	case kdEncryptAES128GCM:
		if len(kek.EncryptionKey) != 16 {
			return nil, wrap(ErrIntegrity, "KD encryption key does not match AES-128-GCM mode")
		}
	case kdEncryptAES256GCM:
		if len(kek.EncryptionKey) != 32 {
			return nil, wrap(ErrIntegrity, "KD encryption key does not match AES-256-GCM mode")
		}
	default:
		return nil, wrap(ErrUnsupported, "unknown KD encryption mode %d", mode)
	}
	block, err := aes.NewCipher(kek.EncryptionKey)
	if err != nil {
		return nil, wrap(ErrUnsupported, "KEK cipher: %v", err)
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		return nil, wrap(ErrUnsupported, "KEK GCM: %v", err)
	}
	if nonceLen != gcm.NonceSize() {
		return nil, wrap(ErrMalformed, "KD nonce size %d", nonceLen)
	}
	nonce := body[kdEnvelopeHeaderLen : kdEnvelopeHeaderLen+nonceLen]
	rest := body[kdEnvelopeHeaderLen+nonceLen:]
	if len(rest) < gcm.Overhead() {
		return nil, wrap(ErrMalformed, "truncated KD ciphertext")
	}
	ciphertext := rest[:len(rest)-gcm.Overhead()]
	tag := rest[len(rest)-gcm.Overhead():]
	sealed := make([]byte, 0, len(ciphertext)+len(tag))
	sealed = append(sealed, ciphertext...)
	sealed = append(sealed, tag...)
	plain, err := gcm.Open(nil, nonce, sealed, nil)
	if err != nil {
		return nil, ErrIntegrity
	}
	decoded, err := parseKeyDownload(plain)
	if err != nil {
		return nil, err
	}
	if decoded.Encrypted {
		return nil, wrap(ErrMalformed, "nested protected KD")
	}
	return decoded, nil
}

// EncodeKD returns the plaintext RFC 6407 KD body. It is exported for test
// vector construction and protocol tooling.
func EncodeKD(kd *KeyDownload) ([]byte, error) {
	if kd == nil || kd.Encrypted {
		return nil, wrap(ErrMalformed, "cannot encode protected KD directly")
	}
	return encodeKeyDownload(kd), nil
}

// EncodeSIGPayload builds the body of an SIG payload.
func EncodeSIGPayload(sigType uint8, signature []byte) []byte {
	body := make([]byte, 4+len(signature))
	body[0] = sigType
	binary.BigEndian.PutUint16(body[2:4], uint16(len(signature)))
	copy(body[4:], signature)
	return body
}
