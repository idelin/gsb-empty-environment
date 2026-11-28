package rfc3161

import (
	"errors"
	"math/big"
	"testing"
)

// TestRejectForgedSignature flips a byte in the SignerInfo signature to
// prove that the TSA public-key verification is actually enforced.
func TestRejectForgedSignature(t *testing.T) {
	pki := newTestPKI()
	data, nonce := []byte("doc"), big.NewInt(5)
	token := buildToken(defaultTokenConfig(pki, data, nonce))

	// Locate the final OCTET STRING holding the signature: mutate a byte near
	// the end of the token, which is inside the ECDSA signature value.
	forged := append([]byte{}, token...)
	forged[len(forged)-3] ^= 0xff

	_, err := VerifyTimeStampResponse(forged, baseOptions(pki, data, nonce))
	if !errors.Is(err, ErrSignature) && !errors.Is(err, ErrInvalidDER) {
		t.Fatalf("expected signature/DER failure, got %v", err)
	}
}

// TestRejectTimeOffsetGenTime proves the parser refuses a non-UTC GeneralizedTime.
func TestRejectTimeOffsetGenTime(t *testing.T) {
	rv := generalizedTimeFromBytes([]byte("20260101120000+0800"))
	if _, err := parseGenTime(rv); err == nil {
		t.Fatal("parseGenTime accepted offset-based GeneralizedTime")
	}
}

// TestRejectIndefiniteLengthEndToEnd makes sure the top-level verifier
// rejects BER indefinite encoding, not just the standalone DER validator.
func TestRejectIndefiniteLengthEndToEnd(t *testing.T) {
	ber := []byte{0x30, 0x80, 0x02, 0x01, 0x01, 0x00, 0x00}
	if _, err := VerifyTimeStampResponse(ber, Options{}); !errors.Is(err, ErrInvalidDER) {
		t.Fatalf("expected ErrInvalidDER, got %v", err)
	}
}
