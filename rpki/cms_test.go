package rpki

import (
	"crypto"
	"crypto/sha256"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"errors"
	"math/big"
	"testing"
	"time"
)

func timeNowUTC() time.Time { return time.Now().UTC() }

func TestStrictDERRejectsTrailingBytes(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), ee, eeKey)

	if err := strictDERWalk(append(append([]byte(nil), signed...), 0x00)); !errors.Is(err, errTrailingBytes) {
		t.Fatalf("expected trailing bytes rejection, got %v", err)
	}
	if _, err := NewValidator().VerifySignedObject(append(signed, 0x00), ca); err == nil {
		t.Fatal("smuggled trailing byte was accepted")
	}
}

func TestStrictDERRejectsIndefiniteLength(t *testing.T) {
	// Construct a minimal SEQUENCE encoded with an indefinite length.
	malformed := []byte{0x30, 0x80, 0x02, 0x01, 0x01, 0x00, 0x00}
	if err := strictDERWalk(malformed); !errors.Is(err, errIndefiniteLength) {
		t.Fatalf("expected indefinite length rejection, got %v", err)
	}
}

func TestStrictDERRejectsNonMinimalLength(t *testing.T) {
	// INTEGER 1 using two-byte long-form length (0x81 0x01).
	malformed := []byte{0x02, 0x81, 0x01, 0x01}
	if err := strictDERWalk(malformed); !errors.Is(err, errNonMinimalLength) {
		t.Fatalf("expected non-minimal length rejection, got %v", err)
	}
}

func TestStrictDERRejectsNonCanonicalInteger(t *testing.T) {
	// INTEGER with redundant leading 0x00.
	malformed := []byte{0x02, 0x02, 0x00, 0x01}
	if err := strictDERWalk(malformed); !errors.Is(err, errors.New("rpki: non-minimal INTEGER encoding (redundant 0x00)")) {
		if err == nil || err.Error() != "rpki: non-minimal INTEGER encoding (redundant 0x00)" {
			t.Fatalf("expected non-minimal integer rejection, got %v", err)
		}
	}
}

func TestStrictDERRejectsUnsortedSet(t *testing.T) {
	first := []byte{0x02, 0x01, 0x02}
	second := []byte{0x02, 0x01, 0x01}
	body := append(append([]byte(nil), first...), second...)
	setDER := append([]byte{0x31, byte(len(body))}, body...)
	if err := strictDERWalk(setDER); err == nil {
		t.Fatal("unsorted SET was accepted")
	}
}

func TestBadSignatureRejected(t *testing.T) {
	ca, caKey, _, _ := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	rogueKey := rsaKey()
	rogueEE := createEE(rogueKey, ca, caKey, buildIPAddrBlocksExtension("10.10.0.0/16"), 11)
	signedRogue := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), rogueEE, rogueKey)

	corrupted := append([]byte(nil), signedRogue...)
	corrupted[len(corrupted)-5] ^= 0xFF
	if _, err := NewValidator().VerifySignedObject(corrupted, ca); !errors.Is(err, ErrBadSignature) {
		if errors.Is(err, ErrNonDER) {
			// Flipping may break DER first on some encodings; both outcomes
			// demonstrate rejection.
			return
		}
		t.Fatalf("expected ErrBadSignature, got %v", err)
	}
}

func TestEECertificateMustNotBeCA(t *testing.T) {
	caKey, eeKey := rsaKey(), rsaKey()
	ca := createCA(caKey, buildIPAddrBlocksExtension("10.0.0.0/8"), 1)

	template := &x509.Certificate{
		SerialNumber:          big.NewInt(2),
		Subject:               pkix.Name{CommonName: "rogue EE"},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(time.Hour),
		BasicConstraintsValid: true,
		IsCA:                  true,
		KeyUsage:              x509.KeyUsageDigitalSignature,
		ExtraExtensions: []pkix.Extension{{
			Id: oidExtPEIPAddrBlocks, Critical: true,
			Value: buildIPAddrBlocksExtension("10.10.0.0/16"),
		}},
	}
	der, err := x509.CreateCertificate(nil, template, ca, eeKey.Public(), caKey)
	if err != nil {
		t.Fatal(err)
	}
	caEE, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatal(err)
	}
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), caEE, eeKey)
	if _, err := NewValidator().VerifySignedObject(signed, ca); !errors.Is(err, ErrEEIsCA) {
		t.Fatalf("expected ErrEEIsCA, got %v", err)
	}
}

func TestEEMustCarryIPBlocks(t *testing.T) {
	caKey, eeKey := rsaKey(), rsaKey()
	ca := createCA(caKey, buildIPAddrBlocksExtension("10.0.0.0/8"), 1)
	template := &x509.Certificate{
		SerialNumber:          big.NewInt(3),
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(time.Hour),
		BasicConstraintsValid: true,
		IsCA:                  false,
		KeyUsage:              x509.KeyUsageDigitalSignature,
	}
	der, err := x509.CreateCertificate(nil, template, ca, eeKey.Public(), caKey)
	if err != nil {
		t.Fatal(err)
	}
	ee, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatal(err)
	}
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), ee, eeKey)
	if _, err := NewValidator().VerifySignedObject(signed, ca); !errors.Is(err, ErrEEMissingIPBlocks) {
		t.Fatalf("expected ErrEEMissingIPBlocks, got %v", err)
	}
}

func TestExpiredEERejected(t *testing.T) {
	caKey, eeKey := rsaKey(), rsaKey()
	ca := createCA(caKey, buildIPAddrBlocksExtension("10.0.0.0/8"), 1)
	template := &x509.Certificate{
		SerialNumber:          big.NewInt(4),
		NotBefore:             time.Now().Add(-2 * time.Hour),
		NotAfter:              time.Now().Add(-time.Hour),
		BasicConstraintsValid: true,
		IsCA:                  false,
		KeyUsage:              x509.KeyUsageDigitalSignature,
		ExtraExtensions: []pkix.Extension{{
			Id: oidExtPEIPAddrBlocks, Critical: true,
			Value: buildIPAddrBlocksExtension("10.10.0.0/16"),
		}},
	}
	der, err := x509.CreateCertificate(nil, template, ca, eeKey.Public(), caKey)
	if err != nil {
		t.Fatal(err)
	}
	ee, _ := x509.ParseCertificate(der)
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), ee, eeKey)
	if _, err := NewValidator().VerifySignedObject(signed, ca); !errors.Is(err, ErrSigningTime) && !errors.Is(err, ErrEEExpired) {
		t.Fatalf("expected expiry-related rejection, got %v", err)
	}
}

func TestMessageDigestTamperRejected(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)

	// Build eContent then alter it after computing signedAttrs; the message
	// digest attribute no longer matches the payload.
	content := buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")})
	signed := buildCMS(oidROA, content, ee, eeKey)

	obj, err := NewValidator().VerifySignedObject(signed, ca)
	if err != nil {
		t.Fatalf("baseline failed: %v", err)
	}
	if len(obj.EContent) == 0 {
		t.Fatal("missing eContent")
	}

	// Re-sign with an inconsistent digest by hand: rebuild attrs with wrong
	// digest while keeping the same eContent.
	bad := buildCMSWithBadDigest(oidROA, content, ee, eeKey)
	if _, err := NewValidator().VerifySignedObject(bad, ca); !errors.Is(err, ErrBadMessageDigest) {
		t.Fatalf("expected ErrBadMessageDigest, got %v", err)
	}
}

func TestCRLRevocationRejected(t *testing.T) {
	caKey, eeKey := rsaKey(), rsaKey()
	ca := createCA(caKey, buildIPAddrBlocksExtension("10.0.0.0/8"), 1)
	ee := createEE(eeKey, ca, caKey, buildIPAddrBlocksExtension("10.10.0.0/16"), 5)

	crlBytes, err := x509.CreateRevocationList(nil, &x509.RevocationList{
		Number:     big.NewInt(1),
		ThisUpdate: time.Now().Add(-time.Hour),
		NextUpdate: time.Now().Add(time.Hour),
		RevokedCertificates: []pkix.RevokedCertificate{{
			SerialNumber:   ee.SerialNumber,
			RevocationTime: time.Now().Add(-30 * time.Minute),
		}},
	}, ca, caKey)
	if err != nil {
		t.Fatal(err)
	}
	crl, err := x509.ParseRevocationList(crlBytes)
	if err != nil {
		t.Fatal(err)
	}

	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), ee, eeKey)
	v := NewValidator()
	v.AddCRL(crl)
	if _, err := v.VerifySignedObject(signed, ca); !errors.Is(err, ErrEERevoked) {
		t.Fatalf("expected ErrEERevoked, got %v", err)
	}
}

func TestWrongContentTypeRejected(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	// Wrap Manifest content under the ROA OID.
	content := buildManifestContent(1, timeNowUTC(), timeNowUTC().Add(time.Hour), nil)
	signed := buildCMS(oidROA, content, ee, eeKey)
	if _, _, err := NewValidator().VerifyManifest(signed, ca, t.TempDir(), nil); !errors.Is(err, ErrManifestContentType) {
		t.Fatalf("expected ErrManifestContentType, got %v", err)
	}
}

// buildCMSWithBadDigest creates a CMS where the message-digest attribute
// intentionally mismatches the eContent, exercising the signedAttrs check.
func buildCMSWithBadDigest(contentType asn1.ObjectIdentifier, eContent []byte, ee *x509.Certificate, eeKey crypto.Signer) []byte {
	encap := encapContentInfo{
		EContentType: contentType,
		EContent:     asn1.RawValue{Class: 2, Tag: 0, Bytes: eContent},
	}
	var issuer asn1.RawValue
	if _, err := asn1.Unmarshal(ee.RawIssuer, &issuer); err != nil {
		panic(err)
	}
	serialDER, _ := asn1.Marshal(ee.SerialNumber)
	var serial asn1.RawValue
	if _, err := asn1.Unmarshal(serialDER, &serial); err != nil {
		panic(err)
	}

	ctDER, _ := asn1.Marshal(contentType)
	var ctVal asn1.RawValue
	if _, err := asn1.Unmarshal(ctDER, &ctVal); err != nil {
		panic(err)
	}
	wrongDigest := make([]byte, sha256.Size)
	wrongDigest[0] = 0xAB
	digestDER, _ := asn1.Marshal(wrongDigest)
	var digestVal asn1.RawValue
	if _, err := asn1.Unmarshal(digestDER, &digestVal); err != nil {
		panic(err)
	}
	timeDER, _ := asn1.Marshal(time.Now().UTC())
	var timeVal asn1.RawValue
	if _, err := asn1.Unmarshal(timeDER, &timeVal); err != nil {
		panic(err)
	}
	attrs := []attribute{
		{Type: oidContentType, Value: setValue(ctVal.FullBytes)},
		{Type: oidMessageDigest, Value: setValue(digestVal.FullBytes)},
		{Type: oidSigningTime, Value: setValue(timeVal.FullBytes)},
	}
	attrBytes, _ := asn1.Marshal(attrs)
	signedAttrs := asn1.RawValue{Class: 2, Tag: 0, IsCompound: true, Bytes: attrBytes}
	full, _ := asn1.Marshal(signedAttrs)
	input := append([]byte(nil), full...)
	input[0] = 0x31
	sig := signBytes(eeKey, input)

	certSet, _ := asn1.Marshal([][]byte{ee.Raw})
	sd := signedData{
		Version:          3,
		DigestAlgorithms: []algorithmIdentifier{{Algorithm: oidSHA256}},
		EncapContentInfo: encap,
		Certificates:     asn1.RawValue{Class: 2, Tag: 0, IsCompound: true, Bytes: certSet},
		SignerInfos: []signerInfo{{
			Version:            1,
			SID:                issuerAndSerialNumber{Issuer: issuer, Serial: serial},
			DigestAlgorithm:    algorithmIdentifier{Algorithm: oidSHA256},
			SignedAttrs:        signedAttrs,
			SignatureAlgorithm: signatureAlgorithm(ee.PublicKey),
			Signature:          asn1.BitString{Bytes: sig, BitLength: len(sig) * 8},
		}},
	}
	sdBytes, _ := asn1.Marshal(sd)
	outer := contentInfo{
		ContentType: oidSignedData,
		Content:     asn1.RawValue{Class: 2, Tag: 0, IsCompound: true, Bytes: sdBytes},
	}
	der, err := asn1.Marshal(outer)
	if err != nil {
		panic(err)
	}
	return der
}
