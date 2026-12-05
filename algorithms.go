package aceoscore

import (
	"crypto/hmac"
	"crypto/sha256"
	"crypto/sha512"
	"fmt"
	"hash"
)

// COSE algorithm identifiers used by the OSCORE profile (RFC 9203) and
// OSCORE itself (RFC 8613). The numeric values are the IANA COSE Algorithms
// registry labels; the OSCORE default suite is HKDF-HMAC-SHA-256 (-10) with
// AES-CCM-16-64-128 (10).
const (
	AlgHKDFSHA256 int64 = -10 // HKDF-HMAC-SHA-256
	AlgHKDFSHA512 int64 = -11 // HKDF-HMAC-SHA-512

	AlgA128GCM        int64 = 1
	AlgA192GCM        int64 = 2
	AlgA256GCM        int64 = 3
	AlgAESCCM1664128  int64 = 10 // AES-CCM-16-64-128 (OSCORE mandatory/default)
	AlgAESCCM16128128 int64 = 11
	AlgAESCCM6464128  int64 = 12
	AlgAESCCM64128128 int64 = 13
	AlgAESCCM1664256  int64 = 14
	AlgAESCCM16128256 int64 = 15
	AlgAESCCM6464256  int64 = 16
	AlgAESCCM64128256 int64 = 17
)

// AEADInfo describes the key/nonce/tag sizes of a COSE AEAD algorithm as
// needed for OSCORE key and Common IV derivation (RFC 8613 §3.2.1, §5.2).
type AEADInfo struct {
	Name     string
	KeyLen   int // derived Sender/Recipient Key length in bytes
	NonceLen int // Common IV / AEAD nonce length in bytes
	TagLen   int // authentication tag length in bytes
}

var aeadAlgorithms = map[int64]AEADInfo{
	AlgA128GCM:        {Name: "A128GCM", KeyLen: 16, NonceLen: 12, TagLen: 16},
	AlgA192GCM:        {Name: "A192GCM", KeyLen: 24, NonceLen: 12, TagLen: 16},
	AlgA256GCM:        {Name: "A256GCM", KeyLen: 32, NonceLen: 12, TagLen: 16},
	AlgAESCCM1664128:  {Name: "AES-CCM-16-64-128", KeyLen: 16, NonceLen: 13, TagLen: 8},
	AlgAESCCM16128128: {Name: "AES-CCM-16-128-128", KeyLen: 16, NonceLen: 13, TagLen: 16},
	AlgAESCCM6464128:  {Name: "AES-CCM-64-64-128", KeyLen: 16, NonceLen: 7, TagLen: 8},
	AlgAESCCM64128128: {Name: "AES-CCM-64-128-128", KeyLen: 16, NonceLen: 7, TagLen: 16},
	AlgAESCCM1664256:  {Name: "AES-CCM-16-64-256", KeyLen: 32, NonceLen: 13, TagLen: 8},
	AlgAESCCM16128256: {Name: "AES-CCM-16-128-256", KeyLen: 32, NonceLen: 13, TagLen: 16},
	AlgAESCCM6464256:  {Name: "AES-CCM-64-64-256", KeyLen: 32, NonceLen: 7, TagLen: 8},
	AlgAESCCM64128256: {Name: "AES-CCM-64-128-256", KeyLen: 32, NonceLen: 7, TagLen: 16},
}

var aeadNames = map[string]int64{
	"A128GCM":            AlgA128GCM,
	"A192GCM":            AlgA192GCM,
	"A256GCM":            AlgA256GCM,
	"AES-CCM-16-64-128":  AlgAESCCM1664128,
	"AES-CCM-16-128-128": AlgAESCCM16128128,
	"AES-CCM-64-64-128":  AlgAESCCM6464128,
	"AES-CCM-64-128-128": AlgAESCCM64128128,
	"AES-CCM-16-64-256":  AlgAESCCM1664256,
	"AES-CCM-16-128-256": AlgAESCCM16128256,
	"AES-CCM-64-64-256":  AlgAESCCM6464256,
	"AES-CCM-64-128-256": AlgAESCCM64128256,
}

// HKDFInfo describes the hash behind a COSE HKDF algorithm identifier.
type HKDFInfo struct {
	Name     string
	HashSize int
	New      func() hash.Hash
}

var hkdfAlgorithms = map[int64]HKDFInfo{
	AlgHKDFSHA256: {Name: "HKDF-HMAC-SHA-256", HashSize: sha256.Size, New: sha256.New},
	AlgHKDFSHA512: {Name: "HKDF-HMAC-SHA-512", HashSize: sha512.Size, New: sha512.New},
}

var hkdfNames = map[string]int64{
	"HKDF-HMAC-SHA-256": AlgHKDFSHA256,
	"HKDF-HMAC-SHA-512": AlgHKDFSHA512,
	"HKDF_SHA_256":      AlgHKDFSHA256,
	"HKDF_SHA_512":      AlgHKDFSHA512,
}

// LookupAEAD resolves a numeric or textual COSE AEAD identifier.
func LookupAEAD(alg int64) (AEADInfo, bool) {
	info, ok := aeadAlgorithms[alg]
	return info, ok
}

// LookupHKDF resolves a numeric or textual COSE HKDF identifier.
func LookupHKDF(alg int64) (HKDFInfo, bool) {
	info, ok := hkdfAlgorithms[alg]
	return info, ok
}

// ResolveAlgID normalizes a CBOR-decoded algorithm value (integer or text
// string) to its numeric COSE identifier.
func ResolveAlgID(v any, names map[string]int64) (int64, bool) {
	if n, ok := toInt64(v); ok {
		return n, true
	}
	if s, ok := toString(v); ok {
		if id, ok := names[s]; ok {
			return id, true
		}
	}
	return 0, false
}

// hkdfExtract implements RFC 5869 HKDF-Extract. A nil/empty salt is replaced
// by a hash-sized zero byte string per RFC 5869.
func hkdfExtract(newHash func() hash.Hash, salt, ikm []byte) []byte {
	if len(salt) == 0 {
		salt = make([]byte, newHash().Size())
	}
	mac := hmac.New(newHash, salt)
	_, _ = mac.Write(ikm)
	return mac.Sum(nil)
}

// hkdfExpand implements RFC 5869 HKDF-Expand.
func hkdfExpand(newHash func() hash.Hash, prk, info []byte, length int) ([]byte, error) {
	if length <= 0 {
		return nil, fmt.Errorf("aceoscore: HKDF output length must be positive")
	}
	h := newHash()
	hashLen := h.Size()
	if length > 255*hashLen {
		return nil, fmt.Errorf("aceoscore: HKDF output length %d too large", length)
	}
	out := make([]byte, 0, length)
	var t []byte
	counter := byte(1)
	for len(out) < length {
		mac := hmac.New(newHash, prk)
		_, _ = mac.Write(t)
		_, _ = mac.Write(info)
		_, _ = mac.Write([]byte{counter})
		t = mac.Sum(nil)
		out = append(out, t...)
		counter++
	}
	return out[:length], nil
}

// HKDF performs the combined HKDF-Extract then HKDF-Expand per RFC 5869.
func HKDF(newHash func() hash.Hash, salt, ikm, info []byte, length int) ([]byte, error) {
	prk := hkdfExtract(newHash, salt, ikm)
	return hkdfExpand(newHash, prk, info, length)
}
