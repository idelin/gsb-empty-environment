package rfc3161

import (
	"encoding/asn1"
	"errors"
	"math/big"
	"testing"
	"time"
)

func TestRejectGenTimeOutsideValidity(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.genTime = pki.leafCert.NotAfter.Add(365 * 24 * time.Hour)

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
	if !errors.Is(err, ErrGenTime) {
		t.Fatalf("expected ErrGenTime for genTime outside validity, got %v", err)
	}
}

func TestRejectNonMinimalDERLength(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	smuggled := inflateTopLevelLength(buildToken(defaultTokenConfig(pki, data, nil)))

	if err := validateDER(smuggled); err == nil {
		t.Fatal("strict validator accepted non-minimal BER length")
	}
	_, err := VerifyTimeStampResponse(smuggled, baseOptions(pki, data, nil))
	if !errors.Is(err, ErrInvalidDER) {
		t.Fatalf("expected ErrInvalidDER for non-minimal length, got %v", err)
	}
}

func TestRejectTrailingBytes(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	token := buildToken(defaultTokenConfig(pki, data, nil))
	padded := append(append([]byte{}, token...), 0x00)

	_, err := VerifyTimeStampResponse(padded, baseOptions(pki, data, nil))
	if !errors.Is(err, ErrInvalidDER) {
		t.Fatalf("expected ErrInvalidDER for trailing bytes, got %v", err)
	}
}

func TestRejectPKIStatusRejectionAndWaiting(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	for _, status := range []int{2, 3} { // rejection, waiting
		cfg := defaultTokenConfig(pki, data, nil)
		cfg.status = status
		_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
		if !errors.Is(err, ErrPKIStatus) {
			t.Fatalf("status %d: expected ErrPKIStatus, got %v", status, err)
		}
	}
}

func TestRejectWrongOuterContentType(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.outerContentType = oidTSTInfo // not id-signedData

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
	if !errors.Is(err, ErrContentType) {
		t.Fatalf("expected ErrContentType, got %v", err)
	}
}

func TestRejectWrongEContentType(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.eContentType = oidSignedData // not id-ct-TSTInfo

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
	if !errors.Is(err, ErrContentType) {
		t.Fatalf("expected ErrContentType for eContentType, got %v", err)
	}
}

func TestRejectMissingSignedAttrs(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.includeSignedAttrs = false

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
	if !errors.Is(err, ErrSignedAttrs) {
		t.Fatalf("expected ErrSignedAttrs, got %v", err)
	}
}

func TestRejectForgedESSCertHash(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.essCertHash = make([]byte, 32) // all-zero fake cert hash

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
	if !errors.Is(err, ErrESSCertID) {
		t.Fatalf("expected ErrESSCertID, got %v", err)
	}
}

func TestRejectDisallowedPolicy(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.policy = testOID("1.9.9.9")

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
	if !errors.Is(err, ErrPolicy) {
		t.Fatalf("expected ErrPolicy, got %v", err)
	}
}

func TestAccuracyEnforcement(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")

	good := 1
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.accuracy = &accuracy{Seconds: optionalInt{Present: true, Value: good}}
	if _, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil)); err != nil {
		t.Fatalf("legal accuracy rejected: %v", err)
	}

	badMillis := 1000
	cfg = defaultTokenConfig(pki, data, nil)
	cfg.accuracy = &accuracy{Millis: optionalInt{Present: true, Value: badMillis}}
	if _, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil)); !errors.Is(err, ErrAccuracy) {
		t.Fatalf("expected ErrAccuracy for millis=1000, got %v", err)
	}

	bigSeconds := 60
	cfg = defaultTokenConfig(pki, data, nil)
	cfg.accuracy = &accuracy{Seconds: optionalInt{Present: true, Value: bigSeconds}}
	if _, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil)); !errors.Is(err, ErrAccuracy) {
		t.Fatalf("expected ErrAccuracy for policy ceiling breach, got %v", err)
	}
}

func TestStrictDERUnitChecks(t *testing.T) {
	cases := map[string][]byte{
		"indefinite length": {0x30, 0x80, 0x02, 0x01, 0x01, 0x00, 0x00},
		"non-minimal integer": {
			0x02, 0x02, 0x00, 0x01, // INTEGER 1 with redundant leading zero
		},
		"constructed primitive": {
			0x24, 0x03, 0x02, 0x01, 0x01, // constructed OCTET STRING
		},
		"boolean bad content": {0x01, 0x01, 0x02},
		"non-minimal length": {
			0x02, 0x81, 0x01, 0x01, // length 1 in long form
		},
		"invalid bit string": {0x03, 0x02, 0x01, 0x81}, // 1 unused bit but low bit set
	}
	for name, der := range cases {
		if err := validateDER(der); err == nil {
			t.Errorf("validateDER accepted %s", name)
		}
	}
}

func TestRejectZeroAndNegativeSerial(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	for _, serial := range []int{0, -5} {
		cfg := defaultTokenConfig(pki, data, nil)
		cfg.serial = serial
		_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
		if !errors.Is(err, ErrSerialNumber) {
			t.Fatalf("serial=%d: expected ErrSerialNumber, got %v", serial, err)
		}
	}
}

func TestRejectUntrustedChain(t *testing.T) {
	pki := newTestPKI()
	data, nonce := []byte("doc"), big.NewInt(3)
	token := buildToken(defaultTokenConfig(pki, data, nonce))

	opts := baseOptions(pki, data, nonce)
	opts.TrustedRoots = newTestPKI().roots // unrelated root
	_, err := VerifyTimeStampResponse(token, opts)
	if !errors.Is(err, ErrInvalidTSACertificate) {
		t.Fatalf("expected chain failure, got %v", err)
	}
}

func TestGenTimeFormatRejections(t *testing.T) {
	bad := []struct {
		name string
		raw  []byte
	}{
		{"offset instead of Z", []byte("20260101120000+0800")},
		{"fractional seconds", []byte("20260101120000.5Z")},
		{"illegal month", []byte("20261301120000Z")},
	}
	for _, tc := range bad {
		rv := asn1.RawValue{
			Class: asn1.ClassUniversal,
			Tag:   asn1.TagGeneralizedTime,
			Bytes: tc.raw,
		}
		if _, err := parseGenTime(rv); err == nil {
			t.Errorf("parseGenTime accepted %s", tc.name)
		}
	}
}
