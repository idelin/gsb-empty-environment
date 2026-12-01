package certverify

import (
	"bytes"
	"crypto/ed25519"
	"errors"
	"strings"
	"testing"
)

func TestParseCertificateExtractsAllFields(t *testing.T) {
	ca := newEd25519CA(t)
	data := buildTestCertificate(t, testCertSpec{
		subjectKey:  newEd25519Subject(t),
		ca:          ca,
		serial:      99,
		certPurpose: CertificateTypeUser,
		keyID:       "alice@example",
		principals:  "alice,bob",
		critical:    map[string]string{"source-address": "10.0.0.0/8"},
		extensions:  map[string]string{"permit-pty": "", "permit-agent-forwarding": ""},
		validAfter:  testValidAfter,
		validBefore: testValidBefore,
		nonce:       []byte("nonce-value"),
	})

	cert, err := ParseCertificate(data)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}
	if cert.CertificateType != CertTypeEd25519 {
		t.Fatalf("CertificateType = %q", cert.CertificateType)
	}
	if cert.KeyType != KeyTypeEd25519 {
		t.Fatalf("KeyType = %q", cert.KeyType)
	}
	if cert.Serial != 99 || cert.Type != CertificateTypeUser || cert.KeyID != "alice@example" {
		t.Fatalf("unexpected scalar fields: %+v", cert)
	}
	if !bytes.Equal(cert.Nonce, []byte("nonce-value")) {
		t.Fatalf("Nonce = %q", cert.Nonce)
	}
	if strings.Join(cert.ValidPrincipals, ",") != "alice,bob" {
		t.Fatalf("ValidPrincipals = %#v", cert.ValidPrincipals)
	}
	if cert.CriticalOptions["source-address"] != "10.0.0.0/8" {
		t.Fatalf("CriticalOptions = %#v", cert.CriticalOptions)
	}
	if _, ok := cert.Extensions["permit-pty"]; !ok {
		t.Fatalf("Extensions = %#v", cert.Extensions)
	}
	if len(cert.Reserved) != 0 {
		t.Fatalf("Reserved = %x", cert.Reserved)
	}
	if cert.SignatureKeyType != KeyTypeEd25519 || cert.SignatureAlgorithm != KeyTypeEd25519 {
		t.Fatalf("CA/signature types = %q/%q", cert.SignatureKeyType, cert.SignatureAlgorithm)
	}
	if len(cert.Signature) != ed25519.SignatureSize {
		t.Fatalf("Signature length = %d", len(cert.Signature))
	}
	if len(cert.SignedData) >= len(data) {
		t.Fatalf("SignedData does not exclude the signature field")
	}
	if !bytes.HasPrefix(data, cert.SignedData) {
		t.Fatalf("SignedData is not a prefix of the certificate")
	}
}

func TestParseCertificateRejectsMalformedWireData(t *testing.T) {
	ca := newEd25519CA(t)
	base := buildTestCertificate(t, defaultTestCert(newEd25519Subject(t), ca))

	t.Run("trailing bytes", func(t *testing.T) {
		_, err := ParseCertificate(append(append([]byte(nil), base...), 0))
		if !errors.Is(err, ErrMalformedCertificate) {
			t.Fatalf("error = %v, want ErrMalformedCertificate", err)
		}
	})

	t.Run("non-empty reserved", func(t *testing.T) {
		spec := defaultTestCert(newEd25519Subject(t), ca)
		spec.reserved = []byte{1}
		_, err := ParseCertificate(buildTestCertificate(t, spec))
		if !errors.Is(err, ErrMalformedCertificate) {
			t.Fatalf("error = %v, want ErrMalformedCertificate", err)
		}
	})

	t.Run("truncated length", func(t *testing.T) {
		_, err := ParseCertificate([]byte{0, 0, 0})
		if !errors.Is(err, ErrMalformedCertificate) {
			t.Fatalf("error = %v, want ErrMalformedCertificate", err)
		}
	})

	t.Run("unsorted critical options", func(t *testing.T) {
		spec := defaultTestCert(newEd25519Subject(t), ca)
		var raw []byte
		raw = appendUnsignedString(raw, "z-option")
		raw = appendUnsignedString(raw, "x")
		raw = appendUnsignedString(raw, "a-option")
		raw = appendUnsignedString(raw, "y")
		spec.criticalRaw = raw
		_, err := ParseCertificate(buildTestCertificate(t, spec))
		if !errors.Is(err, ErrMalformedCertificate) {
			t.Fatalf("error = %v, want ErrMalformedCertificate", err)
		}
	})
}

func TestParseCertificateRejectsUnknownCertificateType(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.certType = "ssh-unknown-cert-v01@openssh.com"

	_, err := ParseCertificate(buildTestCertificate(t, spec))
	if !errors.Is(err, ErrUnsupportedCertificateType) {
		t.Fatalf("error = %v, want ErrUnsupportedCertificateType", err)
	}
}

func TestPublicKeyEqualRejectsDifferentAlgorithms(t *testing.T) {
	edCA := newEd25519CA(t)
	ecCA := newECDSACA(t)
	if publicKeyEqual(edCA.publicKey, ecCA.publicKey) {
		t.Fatal("Ed25519 and ECDSA keys compared equal")
	}
	if publicKeyEqual(ecCA.publicKey, &ed25519.PublicKey{}) {
		t.Fatal("ECDSA and Ed25519 keys compared equal")
	}
	if !publicKeyEqual(ecCA.publicKey, ecCA.publicKey) {
		t.Fatal("identical ECDSA keys compared unequal")
	}
}
