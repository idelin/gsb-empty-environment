package rpki

import (
	"encoding/asn1"
	"errors"
	"testing"
	"time"
)

// mutateSignedData rebuilds a CMS with a custom signedData mutator so the
// structural hardening of VerifySignedObject can be exercised directly.
func rebuildSignedData(t *testing.T, sd *signedData) []byte {
	t.Helper()
	sdBytes, err := asn1.Marshal(*sd)
	if err != nil {
		t.Fatal(err)
	}
	outer := contentInfo{
		ContentType: oidSignedData,
		Content:     asn1.RawValue{Class: 2, Tag: 0, IsCompound: true, Bytes: sdBytes},
	}
	der, err := asn1.Marshal(outer)
	if err != nil {
		t.Fatal(err)
	}
	return der
}

func parseValidSignedData(t *testing.T, signed []byte) *signedData {
	t.Helper()
	var outer contentInfo
	if _, err := asn1.Unmarshal(signed, &outer); err != nil {
		t.Fatal(err)
	}
	var sd signedData
	if _, err := asn1.Unmarshal(outer.Content.Bytes, &sd); err != nil {
		t.Fatal(err)
	}
	return &sd
}

func TestRejectsMultipleSignerInfos(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), ee, eeKey)
	sd := parseValidSignedData(t, signed)
	sd.SignerInfos = append(sd.SignerInfos, sd.SignerInfos[0])

	if _, err := NewValidator().VerifySignedObject(rebuildSignedData(t, sd), ca); err == nil {
		t.Fatal("duplicate SignerInfo must be rejected")
	}
}

func TestRejectsMultipleCertificates(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), ee, eeKey)
	sd := parseValidSignedData(t, signed)

	certSet, _ := asn1.Marshal([][]byte{ee.Raw, ca.Raw})
	sd.Certificates = asn1.RawValue{Class: 2, Tag: 0, IsCompound: true, Bytes: certSet}

	if _, err := NewValidator().VerifySignedObject(rebuildSignedData(t, sd), ca); !errors.Is(err, ErrCertificateCount) {
		t.Fatalf("expected ErrCertificateCount, got %v", err)
	}
}

func TestRejectsNonSHA256Digest(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), ee, eeKey)
	sd := parseValidSignedData(t, signed)

	oidSHA1 := asn1.ObjectIdentifier{1, 3, 14, 3, 2, 26}
	sd.DigestAlgorithms = []algorithmIdentifier{{Algorithm: oidSHA1}}
	sd.SignerInfos[0].DigestAlgorithm = algorithmIdentifier{Algorithm: oidSHA1}

	if _, err := NewValidator().VerifySignedObject(rebuildSignedData(t, sd), ca); !errors.Is(err, ErrBadDigestAlgorithm) {
		t.Fatalf("expected ErrBadDigestAlgorithm, got %v", err)
	}
}

func TestRejectsCRLsInSignedData(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), ee, eeKey)
	sd := parseValidSignedData(t, signed)
	sd.CRLs = asn1.RawValue{Class: 2, Tag: 1, Bytes: []byte{0x30, 0x00}}

	if _, err := NewValidator().VerifySignedObject(rebuildSignedData(t, sd), ca); !errors.Is(err, ErrCRLsPresent) {
		t.Fatalf("expected ErrCRLsPresent, got %v", err)
	}
}

func TestSetClockControlsValidity(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), ee, eeKey)

	v := NewValidator()
	future := time.Now().Add(48 * time.Hour)
	v.SetClock(func() time.Time { return future })
	if _, err := v.VerifySignedObject(signed, ca); !errors.Is(err, ErrEEExpired) &&
		!errors.Is(err, ErrSigningTime) {
		t.Fatalf("expected time-based rejection with custom clock, got %v", err)
	}

	v.SetClock(func() time.Time { return time.Now() })
	if _, err := v.VerifySignedObject(signed, ca); err != nil {
		t.Fatalf("object should verify with restored clock: %v", err)
	}
}

func TestNilParentCARejected(t *testing.T) {
	if _, err := NewValidator().VerifySignedObject(nil, nil); err == nil {
		t.Fatal("nil parent CA must be rejected")
	}
}
