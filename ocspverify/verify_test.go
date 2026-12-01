package ocspverify_test

import (
	"bytes"
	"crypto/sha256"
	"crypto/x509"
	"crypto/x509/pkix"
	"errors"
	"math/big"
	"testing"
	"time"

	"formal.local/w02-f8efd6b2df/ocspverify"
)

func requireErrorIs(t *testing.T, err error, target error) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error wrapping %v, got nil", target)
	}
	if !errors.Is(err, target) {
		t.Fatalf("expected error wrapping %v, got %v", target, err)
	}
}

func TestStrictDERDecoderRejectsInvalidEncodings(t *testing.T) {
	valid := derSequence(derInteger(big.NewInt(1)))
	if _, err := ocspverify.ParseDER(valid); err != nil {
		t.Fatalf("valid DER rejected: %v", err)
	}

	tests := []struct {
		name string
		data []byte
	}{
		{name: "indefinite length", data: []byte{0x30, 0x80, 0x02, 0x01, 0x01}},
		{name: "non-minimal long length", data: []byte{0x30, 0x81, 0x03, 0x02, 0x01, 0x01}},
		{name: "non-minimal leading zero length", data: []byte{0x30, 0x82, 0x00, 0x01, 0x02, 0x01, 0x01}},
		{name: "trailing bytes", data: append(append([]byte(nil), valid...), 0x00)},
		{name: "truncated TLV", data: valid[:len(valid)-1]},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			_, err := ocspverify.ParseDER(tc.data)
			requireErrorIs(t, err, ocspverify.ErrMalformedDER)
		})
	}
}

func TestCertificateIDUsesCanonicalRFC6960Hashes(t *testing.T) {
	fixture := newECFixture(t)
	certID, err := ocspverify.CalculateCertID(fixture.targetCert, fixture.caCert, ocspverify.OIDSHA256, false)
	if err != nil {
		t.Fatalf("CalculateCertID: %v", err)
	}

	expectedName := sha256.Sum256(fixture.caCert.RawSubject)
	if !bytes.Equal(certID.IssuerNameHash, expectedName[:]) {
		t.Fatalf("issuerNameHash mismatch")
	}

	expectedKeyHash := issuerKeyHashWithStdASN1(t, fixture.caCert, func(value []byte) []byte {
		sum := sha256.Sum256(value)
		return sum[:]
	})
	if !bytes.Equal(certID.IssuerKeyHash, expectedKeyHash) {
		t.Fatalf("issuerKeyHash mismatch: package uses wrong BIT STRING input")
	}
	if certID.SerialNumber.Cmp(fixture.targetCert.SerialNumber) != 0 {
		t.Fatalf("serial mismatch: got %s want %s", certID.SerialNumber, fixture.targetCert.SerialNumber)
	}
}

func TestVerifyCADirectResponseAllStatuses(t *testing.T) {
	fixture := newECFixture(t)
	tests := []struct {
		name      string
		status    string
		want      ocspverify.CertStatusKind
		revokedAt time.Time
	}{
		{name: "good", status: "good", want: ocspverify.CertGood},
		{name: "revoked", status: "revoked", want: ocspverify.CertRevoked, revokedAt: fixture.now.Add(-2 * time.Hour)},
		{name: "unknown", status: "unknown", want: ocspverify.CertUnknown},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			responseDER := buildOCSPResponse(t, ocspBuildConfig{
				Target:        fixture.targetCert,
				Issuer:        fixture.caCert,
				Signer:        fixture.caKey,
				SignerCert:    fixture.caCert,
				ResponderMode: "name-issuer",
				Status:        tc.status,
				RevokedAt:     tc.revokedAt,
				ThisUpdate:    fixture.now.Add(-time.Minute),
				NextUpdate:    ptrTime(fixture.now.Add(24 * time.Hour)),
				ProducedAt:    fixture.now,
			})

			result, err := ocspverify.VerifyResponse(responseDER, fixture.targetCert, fixture.caCert, testPolicy(fixture.now))
			if err != nil {
				t.Fatalf("VerifyResponse: %v", err)
			}
			if result.Status != tc.want {
				t.Fatalf("status = %d, want %d", result.Status, tc.want)
			}
			if result.SignerKind != ocspverify.SignerCA {
				t.Fatalf("signer kind = %d, want CA direct", result.SignerKind)
			}
			if !bytes.Equal(result.Signer.Raw, fixture.caCert.Raw) {
				t.Fatalf("signer is not the configured issuer CA")
			}
			if tc.status == "revoked" && !result.SingleResponse.Status.RevokedAt.Equal(tc.revokedAt) {
				t.Fatalf("revokedAt = %s, want %s", result.SingleResponse.Status.RevokedAt, tc.revokedAt)
			}

			parsed, err := ocspverify.ParseOCSPResponse(responseDER)
			if err != nil {
				t.Fatalf("ParseOCSPResponse: %v", err)
			}
			if parsed.Status != ocspverify.OCSPStatusSuccessful {
				t.Fatalf("status = %d", parsed.Status)
			}
			if !parsed.ResponseType.Equal(ocspverify.OIDOCSPBasic) || parsed.Basic == nil {
				t.Fatalf("missing id-pkix-ocsp-basic response")
			}
			if len(parsed.Basic.TBSResponseData) == 0 || parsed.Basic.TBSResponseData[0] != 0x30 {
				t.Fatalf("tbsResponseData was not preserved as a full DER SEQUENCE")
			}
			if len(parsed.Basic.Certificates) != 0 {
				t.Fatalf("CA direct response should not contain embedded certificates")
			}
			if len(parsed.Basic.Signature) == 0 {
				t.Fatalf("signature missing")
			}
		})
	}
}

func TestVerifyDelegatedResponderWithOCSPSigningEKU(t *testing.T) {
	fixture := newECFixture(t)
	responseDER := buildOCSPResponse(t, ocspBuildConfig{
		Target:            fixture.targetCert,
		Issuer:            fixture.caCert,
		Signer:            fixture.responderKey,
		SignerCert:        fixture.responderCert,
		IncludeSignerCert: true,
		ResponderMode:     "name-signer",
		Status:            "good",
		ThisUpdate:        fixture.now.Add(-time.Minute),
		NextUpdate:        ptrTime(fixture.now.Add(2 * time.Hour)),
		ProducedAt:        fixture.now,
	})

	parsed, err := ocspverify.ParseOCSPResponse(responseDER)
	if err != nil {
		t.Fatalf("ParseOCSPResponse: %v", err)
	}
	if len(parsed.Basic.Certificates) != 1 || !bytes.Equal(parsed.Basic.Certificates[0].Raw, fixture.responderCert.Raw) {
		t.Fatalf("embedded responder certificate mismatch")
	}

	result, err := ocspverify.VerifyResponse(responseDER, fixture.targetCert, fixture.caCert, testPolicy(fixture.now))
	if err != nil {
		t.Fatalf("VerifyResponse delegated: %v", err)
	}
	if result.SignerKind != ocspverify.SignerDelegatedResponder {
		t.Fatalf("signer kind = %d, want delegated responder", result.SignerKind)
	}
	if !bytes.Equal(result.Signer.Raw, fixture.responderCert.Raw) {
		t.Fatalf("verified signer is not the embedded OCSP responder")
	}
	if result.Status != ocspverify.CertGood {
		t.Fatalf("status = %d, want good", result.Status)
	}
}

func TestVerifyResponderByKeyIdentity(t *testing.T) {
	fixture := newECFixture(t)
	responseDER := buildOCSPResponse(t, ocspBuildConfig{
		Target:            fixture.targetCert,
		Issuer:            fixture.caCert,
		Signer:            fixture.responderKey,
		SignerCert:        fixture.responderCert,
		IncludeSignerCert: true,
		ResponderMode:     "key-signer",
		ThisUpdate:        fixture.now.Add(-time.Minute),
		NextUpdate:        ptrTime(fixture.now.Add(time.Hour)),
		ProducedAt:        fixture.now,
	})
	if _, err := ocspverify.VerifyResponse(responseDER, fixture.targetCert, fixture.caCert, testPolicy(fixture.now)); err != nil {
		t.Fatalf("byKey ResponderID should match signer: %v", err)
	}
}

func TestUnauthorizedResponderMissingOCSPSigningEKU(t *testing.T) {
	fixture := newECFixture(t)
	responseDER := buildOCSPResponse(t, ocspBuildConfig{
		Target:            fixture.targetCert,
		Issuer:            fixture.caCert,
		Signer:            fixture.rogueKey,
		SignerCert:        fixture.rogueCert,
		IncludeSignerCert: true,
		ResponderMode:     "name-signer",
		ThisUpdate:        fixture.now.Add(-time.Minute),
		NextUpdate:        ptrTime(fixture.now.Add(time.Hour)),
		ProducedAt:        fixture.now,
	})

	_, err := ocspverify.VerifyResponse(responseDER, fixture.targetCert, fixture.caCert, testPolicy(fixture.now))
	requireErrorIs(t, err, ocspverify.ErrUnauthorizedResponder)
}

func TestDelegatedResponderMustBeIssuedBySameCA(t *testing.T) {
	fixture := newECFixture(t)
	otherCAKey := mustECKey(t)
	otherCATemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(2),
		Subject:               pkix.Name{CommonName: "Other Test CA"},
		NotBefore:             fixture.now.Add(-24 * time.Hour),
		NotAfter:              fixture.now.Add(10 * 365 * 24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
		SignatureAlgorithm:    x509.ECDSAWithSHA256,
	}
	otherCA := mustCreateCertificate(t, otherCATemplate, otherCATemplate, otherCAKey.Public(), otherCAKey)

	wrongResponderKey := mustECKey(t)
	wrongResponderTemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(3001),
		Subject:               pkix.Name{CommonName: "Responder From Other CA"},
		NotBefore:             fixture.now.Add(-time.Hour),
		NotAfter:              fixture.now.Add(24 * time.Hour),
		KeyUsage:              x509.KeyUsageDigitalSignature,
		BasicConstraintsValid: true,
		IsCA:                  false,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageOCSPSigning},
		SignatureAlgorithm:    x509.ECDSAWithSHA256,
	}
	wrongResponder := mustCreateCertificate(t, wrongResponderTemplate, otherCA, wrongResponderKey.Public(), otherCAKey)

	responseDER := buildOCSPResponse(t, ocspBuildConfig{
		Target:            fixture.targetCert,
		Issuer:            fixture.caCert,
		Signer:            wrongResponderKey,
		SignerCert:        wrongResponder,
		IncludeSignerCert: true,
		ResponderMode:     "name-signer",
		ThisUpdate:        fixture.now.Add(-time.Minute),
		NextUpdate:        ptrTime(fixture.now.Add(time.Hour)),
		ProducedAt:        fixture.now,
	})

	_, err := ocspverify.VerifyResponse(responseDER, fixture.targetCert, fixture.caCert, testPolicy(fixture.now))
	requireErrorIs(t, err, ocspverify.ErrCertificateChain)
}

func TestCertIDSerialAndCrossCertificateGraftRejected(t *testing.T) {
	fixture := newECFixture(t)
	policy := testPolicy(fixture.now)

	t.Run("response for another certificate presented to target", func(t *testing.T) {
		responseForOther := buildOCSPResponse(t, ocspBuildConfig{
			Target:        fixture.otherCert,
			Issuer:        fixture.caCert,
			Signer:        fixture.caKey,
			SignerCert:    fixture.caCert,
			ResponderMode: "name-issuer",
			ThisUpdate:    fixture.now.Add(-time.Minute),
			NextUpdate:    ptrTime(fixture.now.Add(time.Hour)),
			ProducedAt:    fixture.now,
		})
		_, err := ocspverify.VerifyResponse(responseForOther, fixture.targetCert, fixture.caCert, policy)
		requireErrorIs(t, err, ocspverify.ErrCertIDMismatch)
	})

	t.Run("CertID serial does not equal target serial", func(t *testing.T) {
		responseWithWrongSerial := buildOCSPResponse(t, ocspBuildConfig{
			Target:        fixture.targetCert,
			Issuer:        fixture.caCert,
			CertIDSerial:  big.NewInt(9999),
			Signer:        fixture.caKey,
			SignerCert:    fixture.caCert,
			ResponderMode: "name-issuer",
			ThisUpdate:    fixture.now.Add(-time.Minute),
			NextUpdate:    ptrTime(fixture.now.Add(time.Hour)),
			ProducedAt:    fixture.now,
		})
		_, err := ocspverify.VerifyResponse(responseWithWrongSerial, fixture.targetCert, fixture.caCert, policy)
		requireErrorIs(t, err, ocspverify.ErrCertIDMismatch)
	})
}

func TestMissingNextUpdateRejected(t *testing.T) {
	fixture := newECFixture(t)
	responseDER := buildOCSPResponse(t, ocspBuildConfig{
		Target:         fixture.targetCert,
		Issuer:         fixture.caCert,
		Signer:         fixture.caKey,
		SignerCert:     fixture.caCert,
		ResponderMode:  "name-issuer",
		ThisUpdate:     fixture.now.Add(-time.Minute),
		OmitNextUpdate: true,
		ProducedAt:     fixture.now,
	})
	_, err := ocspverify.VerifyResponse(responseDER, fixture.targetCert, fixture.caCert, testPolicy(fixture.now))
	requireErrorIs(t, err, ocspverify.ErrMissingNextUpdate)
}

func TestExpiredReplayRejected(t *testing.T) {
	fixture := newECFixture(t)
	responseDER := buildOCSPResponse(t, ocspBuildConfig{
		Target:        fixture.targetCert,
		Issuer:        fixture.caCert,
		Signer:        fixture.caKey,
		SignerCert:    fixture.caCert,
		ResponderMode: "name-issuer",
		ThisUpdate:    fixture.now.Add(-2 * time.Hour),
		NextUpdate:    ptrTime(fixture.now.Add(-10 * time.Minute)),
		ProducedAt:    fixture.now.Add(-2 * time.Hour),
	})
	policy := testPolicy(fixture.now)
	policy.ClockSkew = time.Minute
	_, err := ocspverify.VerifyResponse(responseDER, fixture.targetCert, fixture.caCert, policy)
	requireErrorIs(t, err, ocspverify.ErrResponseExpired)
}

func TestFreshnessWindowTooLargeRejected(t *testing.T) {
	fixture := newECFixture(t)
	responseDER := buildOCSPResponse(t, ocspBuildConfig{
		Target:        fixture.targetCert,
		Issuer:        fixture.caCert,
		Signer:        fixture.caKey,
		SignerCert:    fixture.caCert,
		ResponderMode: "name-issuer",
		ThisUpdate:    fixture.now.Add(-24 * time.Hour),
		NextUpdate:    ptrTime(fixture.now.Add(8 * 24 * time.Hour)),
		ProducedAt:    fixture.now.Add(-24 * time.Hour),
	})
	_, err := ocspverify.VerifyResponse(responseDER, fixture.targetCert, fixture.caCert, testPolicy(fixture.now))
	requireErrorIs(t, err, ocspverify.ErrFreshnessTooLarge)
}

func TestFutureThisUpdateRejected(t *testing.T) {
	fixture := newECFixture(t)
	responseDER := buildOCSPResponse(t, ocspBuildConfig{
		Target:        fixture.targetCert,
		Issuer:        fixture.caCert,
		Signer:        fixture.caKey,
		SignerCert:    fixture.caCert,
		ResponderMode: "name-issuer",
		ThisUpdate:    fixture.now.Add(10 * time.Minute),
		NextUpdate:    ptrTime(fixture.now.Add(20 * time.Minute)),
		ProducedAt:    fixture.now,
	})
	_, err := ocspverify.VerifyResponse(responseDER, fixture.targetCert, fixture.caCert, testPolicy(fixture.now))
	requireErrorIs(t, err, ocspverify.ErrThisUpdateFuture)
}

func TestNonceMatchingMismatchAndMissing(t *testing.T) {
	fixture := newECFixture(t)
	nonce := []byte("request-nonce-0123456789")
	responseWithNonce := buildOCSPResponse(t, ocspBuildConfig{
		Target:        fixture.targetCert,
		Issuer:        fixture.caCert,
		Signer:        fixture.caKey,
		SignerCert:    fixture.caCert,
		ResponderMode: "name-issuer",
		ThisUpdate:    fixture.now.Add(-time.Minute),
		NextUpdate:    ptrTime(fixture.now.Add(time.Hour)),
		ProducedAt:    fixture.now,
		Nonce:         nonce,
	})

	matchingPolicy := testPolicy(fixture.now)
	matchingPolicy.ExpectedNonce = append([]byte(nil), nonce...)
	if _, err := ocspverify.VerifyResponse(responseWithNonce, fixture.targetCert, fixture.caCert, matchingPolicy); err != nil {
		t.Fatalf("matching Nonce should verify: %v", err)
	}

	mismatchPolicy := testPolicy(fixture.now)
	mismatchPolicy.ExpectedNonce = []byte("different-request-nonce")
	_, err := ocspverify.VerifyResponse(responseWithNonce, fixture.targetCert, fixture.caCert, mismatchPolicy)
	requireErrorIs(t, err, ocspverify.ErrNonceMismatch)

	responseWithoutNonce := buildOCSPResponse(t, ocspBuildConfig{
		Target:        fixture.targetCert,
		Issuer:        fixture.caCert,
		Signer:        fixture.caKey,
		SignerCert:    fixture.caCert,
		ResponderMode: "name-issuer",
		ThisUpdate:    fixture.now.Add(-time.Minute),
		NextUpdate:    ptrTime(fixture.now.Add(time.Hour)),
		ProducedAt:    fixture.now,
	})
	missingPolicy := testPolicy(fixture.now)
	missingPolicy.ExpectedNonce = nonce
	_, err = ocspverify.VerifyResponse(responseWithoutNonce, fixture.targetCert, fixture.caCert, missingPolicy)
	requireErrorIs(t, err, ocspverify.ErrNonceMissing)
}

func TestSHA1CertIDPolicyCanBeDisabled(t *testing.T) {
	fixture := newECFixture(t)
	responseSHA1 := buildOCSPResponse(t, ocspBuildConfig{
		Target:        fixture.targetCert,
		Issuer:        fixture.caCert,
		HashOID:       ocspverify.OIDSHA1,
		Signer:        fixture.caKey,
		SignerCert:    fixture.caCert,
		ResponderMode: "name-issuer",
		ThisUpdate:    fixture.now.Add(-time.Minute),
		NextUpdate:    ptrTime(fixture.now.Add(time.Hour)),
		ProducedAt:    fixture.now,
	})

	allowed := testPolicy(fixture.now)
	allowed.AllowSHA1 = true
	if _, err := ocspverify.VerifyResponse(responseSHA1, fixture.targetCert, fixture.caCert, allowed); err != nil {
		t.Fatalf("SHA-1 CertID with policy enabled should verify: %v", err)
	}

	denied := testPolicy(fixture.now)
	denied.AllowSHA1 = false
	_, err := ocspverify.VerifyResponse(responseSHA1, fixture.targetCert, fixture.caCert, denied)
	requireErrorIs(t, err, ocspverify.ErrSHA1Disabled)
}

func TestVerifyRSACADirectSHA256Signature(t *testing.T) {
	now := testNow
	caKey := mustRSAKey(t, 2048)
	caTemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(4001),
		Subject:               pkix.Name{Organization: []string{"RSA Test CA"}, CommonName: "RSA Test Root CA"},
		NotBefore:             now.Add(-24 * time.Hour),
		NotAfter:              now.Add(10 * 365 * 24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
		SignatureAlgorithm:    x509.SHA256WithRSA,
	}
	caCert := mustCreateCertificate(t, caTemplate, caTemplate, caKey.Public(), caKey)

	targetKey := mustRSAKey(t, 2048)
	targetTemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(4101),
		Subject:               pkix.Name{CommonName: "rsa-target.example"},
		DNSNames:              []string{"rsa-target.example"},
		NotBefore:             now.Add(-time.Hour),
		NotAfter:              now.Add(365 * 24 * time.Hour),
		KeyUsage:              x509.KeyUsageDigitalSignature,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		SignatureAlgorithm:    x509.SHA256WithRSA,
		BasicConstraintsValid: true,
	}
	targetCert := mustCreateCertificate(t, targetTemplate, caCert, targetKey.Public(), caKey)

	responseDER := buildOCSPResponse(t, ocspBuildConfig{
		Target:        targetCert,
		Issuer:        caCert,
		Signer:        caKey,
		SignerCert:    caCert,
		SignOID:       ocspverify.OIDSHA256WithRSA,
		ResponderMode: "name-issuer",
		ThisUpdate:    now.Add(-time.Minute),
		NextUpdate:    ptrTime(now.Add(24 * time.Hour)),
		ProducedAt:    now,
	})
	result, err := ocspverify.VerifyResponse(responseDER, targetCert, caCert, testPolicy(now))
	if err != nil {
		t.Fatalf("RSA CA direct verification failed: %v", err)
	}
	if result.SignerKind != ocspverify.SignerCA || result.Status != ocspverify.CertGood {
		t.Fatalf("unexpected RSA result: kind=%d status=%d", result.SignerKind, result.Status)
	}
}

func TestTamperedSignatureRejected(t *testing.T) {
	fixture := newECFixture(t)
	responseDER := buildOCSPResponse(t, ocspBuildConfig{
		Target:        fixture.targetCert,
		Issuer:        fixture.caCert,
		Signer:        fixture.caKey,
		SignerCert:    fixture.caCert,
		ResponderMode: "name-issuer",
		ThisUpdate:    fixture.now.Add(-time.Minute),
		NextUpdate:    ptrTime(fixture.now.Add(time.Hour)),
		ProducedAt:    fixture.now,
	})
	tampered := append([]byte(nil), responseDER...)
	tampered[len(tampered)-1] ^= 0xff
	_, err := ocspverify.VerifyResponse(tampered, fixture.targetCert, fixture.caCert, testPolicy(fixture.now))
	requireErrorIs(t, err, ocspverify.ErrSignature)
}

func TestVerifyRejectsNonSuccessStatusAndWrongResponseType(t *testing.T) {
	fixture := newECFixture(t)
	policy := testPolicy(fixture.now)

	nonSuccess := derSequence(derEnumerated(int(ocspverify.OCSPStatusUnauthorized)))
	_, err := ocspverify.VerifyResponse(nonSuccess, fixture.targetCert, fixture.caCert, policy)
	requireErrorIs(t, err, ocspverify.ErrUnsupportedStatus)

	validResponse := buildOCSPResponse(t, ocspBuildConfig{
		Target:        fixture.targetCert,
		Issuer:        fixture.caCert,
		Signer:        fixture.caKey,
		SignerCert:    fixture.caCert,
		ResponderMode: "name-issuer",
		ThisUpdate:    fixture.now.Add(-time.Minute),
		NextUpdate:    ptrTime(fixture.now.Add(time.Hour)),
		ProducedAt:    fixture.now,
	})
	wrongType := bytes.Replace(
		validResponse,
		derOID(ocspverify.OIDOCSPBasic),
		derOID(ocspverify.OIDOCSPNonce),
		1,
	)
	if bytes.Equal(wrongType, validResponse) {
		t.Fatal("test setup failed to replace responseType OID")
	}
	_, err = ocspverify.VerifyResponse(wrongType, fixture.targetCert, fixture.caCert, policy)
	requireErrorIs(t, err, ocspverify.ErrUnsupportedResponseType)
}
