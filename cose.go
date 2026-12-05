package aceoscore

import (
	"crypto/hmac"
	"crypto/sha256"
	"crypto/sha512"
	"hash"
)

// COSE HMAC algorithm identifiers (IANA COSE Algorithms), used by the
// built-in test/example COSE_Sign1 protector. Production deployments inject
// their own CWTProtector backed by their COSE stack (e.g. ES256/EdDSA).
const (
	COSEAlgHMAC256256 int64 = 4
	COSEAlgHMAC384384 int64 = 5
	COSEAlgHMAC512512 int64 = 6
)

func hmacHashForCOSE(alg int64) (func() hash.Hash, int, bool) {
	switch alg {
	case COSEAlgHMAC256256:
		return sha256.New, sha256.Size, true
	case COSEAlgHMAC384384:
		return sha512.New384, sha512.Size384, true
	case COSEAlgHMAC512512:
		return sha512.New, sha512.Size, true
	default:
		return nil, 0, false
	}
}

// SignCOSESign1HMAC builds a tagged COSE_Sign1 structure (tag 18) with an
// HMAC signature over the RFC 8152 Sig_structure and returns its CBOR
// encoding. The payload is the CBOR CWT claims set. It is provided for tests
// and as a reference for wiring injected verifiers.
func SignCOSESign1HMAC(claimsCBOR, key []byte, alg int64) ([]byte, error) {
	newHash, _, ok := hmacHashForCOSE(alg)
	if !ok {
		return nil, wrap(ErrUnsupportedAlgorithm, "COSE HMAC alg %d not supported by built-in helper", alg)
	}
	protectedMap := map[uint64]any{1: alg}
	protectedCBOR, err := MarshalCBOR(protectedMap)
	if err != nil {
		return nil, err
	}
	sigStruct, err := MarshalCBOR([]any{
		"Signature1",
		protectedCBOR, // body_protected: encoded protected header map as bstr content
		[]byte{},      // external_aad
		claimsCBOR,    // payload (CWT claims CBOR)
	})
	if err != nil {
		return nil, err
	}
	mac := hmac.New(newHash, key)
	_, _ = mac.Write(sigStruct)
	signature := mac.Sum(nil)

	sign1 := []any{
		protectedCBOR, // protected headers (bstr of encoded map)
		map[any]any{}, // unprotected headers
		claimsCBOR,    // payload
		signature,     // signature
	}
	return MarshalCBOR(CBORTag{Tag: 18, Value: sign1})
}

// HMACCOSEProtector is a CWTProtector that verifies a COSE_Sign1 token
// (tagged or untagged) using a symmetric HMAC key. It demonstrates the
// injection boundary with the standard library only; asymmetric COSE
// verification (ES256 etc.) is supplied by the caller's own protector.
type HMACCOSEProtector struct {
	Key []byte
	Alg int64
}

// UnprotectCWT implements CWTProtector.
func (p *HMACCOSEProtector) UnprotectCWT(token []byte) ([]byte, error) {
	newHash, hashSize, ok := hmacHashForCOSE(p.Alg)
	if !ok {
		return nil, wrap(ErrUnsupportedAlgorithm, "COSE HMAC alg %d unsupported", p.Alg)
	}
	v, err := DecodeCBOR(token)
	if err != nil {
		return nil, wrap(ErrTokenProtector, "decode COSE_Sign1: %v", err)
	}
	arr, ok := coseArray(v)
	if !ok || len(arr) != 4 {
		return nil, wrap(ErrTokenProtector, "token is not a COSE_Sign1 array of 4 elements")
	}
	protected, ok := toBytes(arr[0])
	if !ok {
		return nil, wrap(ErrTokenProtector, "COSE_Sign1 protected header must be a byte string")
	}
	// Unprotected headers are arr[1] (map); not needed for HMAC verification.
	payload, ok := toBytes(arr[2])
	if !ok {
		return nil, wrap(ErrTokenProtector, "COSE_Sign1 payload must be a byte string")
	}
	signature, ok := toBytes(arr[3])
	if !ok {
		return nil, wrap(ErrTokenProtector, "COSE_Sign1 signature must be a byte string")
	}

	sigStruct, err := MarshalCBOR([]any{
		"Signature1",
		protected,
		[]byte{},
		payload,
	})
	if err != nil {
		return nil, wrap(ErrTokenProtector, "build Sig_structure: %v", err)
	}
	mac := hmac.New(newHash, p.Key)
	_, _ = mac.Write(sigStruct)
	expected := mac.Sum(nil)
	if len(signature) != hashSize || !hmac.Equal(signature, expected) {
		return nil, wrap(ErrTokenProtector, "COSE_Sign1 HMAC verification failed")
	}
	return payload, nil
}

func coseArray(v any) ([]any, bool) {
	if tag, ok := v.(CBORTag); ok {
		v = tag.Value
	}
	arr, ok := v.([]any)
	return arr, ok
}
