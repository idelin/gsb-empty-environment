package certverify

import (
	"crypto"
	"errors"
	"strings"
	"testing"
	"time"
)

func TestVerifyEd25519Certificate(t *testing.T) {
	ca := newEd25519CA(t)
	data := buildTestCertificate(t, defaultTestCert(newEd25519Subject(t), ca))

	cert, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice"))
	if err != nil {
		t.Fatalf("VerifyCertificate: %v", err)
	}
	if cert.Type != CertificateTypeUser {
		t.Fatalf("type = %v", cert.Type)
	}
}

func TestVerifyECDSACertificate(t *testing.T) {
	ca := newECDSACA(t)
	subject, _ := newECDSAKey(t)
	data := buildTestCertificate(t, defaultTestCert(subject, ca))

	cert, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice"))
	if err != nil {
		t.Fatalf("VerifyCertificate: %v", err)
	}
	if cert.KeyType != KeyTypeECDSA || cert.SignatureKeyType != KeyTypeECDSA {
		t.Fatalf("key types = %q/%q", cert.KeyType, cert.SignatureKeyType)
	}
}

func TestVerifyECDSACompatibilityDEREncoding(t *testing.T) {
	ca := newECDSACA(t)
	subject, _ := newECDSAKey(t)
	spec := defaultTestCert(subject, ca)
	spec.ecdsaDER = true
	data := buildTestCertificate(t, spec)

	if _, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice")); err != nil {
		t.Fatalf("DER-encoded ECDSA signature rejected: %v", err)
	}
}

func TestVerifyRSACertificates(t *testing.T) {
	ca := newRSACA(t)
	subject := newRSAKey(t)

	for _, test := range []struct {
		name      string
		certType  string
		algorithm string
	}{
		{name: "rsa-sha2-256 certificate spelling", certType: CertTypeRSASHA256, algorithm: "rsa-sha2-256"},
		{name: "standard certificate spelling", certType: CertTypeRSA, algorithm: "rsa-sha2-512"},
	} {
		t.Run(test.name, func(t *testing.T) {
			spec := defaultTestCert(subject, ca)
			spec.certType = test.certType
			spec.signatureAlgorithm = test.algorithm
			data := buildTestCertificate(t, spec)

			cert, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice"))
			if err != nil {
				t.Fatalf("VerifyCertificate: %v", err)
			}
			if cert.KeyType != KeyTypeRSA || cert.SignatureAlgorithm != test.algorithm {
				t.Fatalf("key/signature algorithms = %q/%q", cert.KeyType, cert.SignatureAlgorithm)
			}
		})
	}
}

func TestVerifyRejectsUserHostTypeConfusion(t *testing.T) {
	ca := newEd25519CA(t)
	subject := newEd25519Subject(t)

	hostSpec := defaultTestCert(subject, ca)
	hostSpec.certPurpose = CertificateTypeHost
	hostData := buildTestCertificate(t, hostSpec)
	if _, err := VerifyCertificate(hostData, verifyOptionsFor(ca, CertificateTypeUser, "alice")); !errors.Is(err, ErrCertificateTypeMismatch) {
		t.Fatalf("host certificate as user: error = %v, want ErrCertificateTypeMismatch", err)
	}

	userSpec := defaultTestCert(subject, ca)
	userSpec.certPurpose = CertificateTypeUser
	userData := buildTestCertificate(t, userSpec)
	if _, err := VerifyCertificate(userData, verifyOptionsFor(ca, CertificateTypeHost, "server.example")); !errors.Is(err, ErrCertificateTypeMismatch) {
		t.Fatalf("user certificate as host: error = %v, want ErrCertificateTypeMismatch", err)
	}
}

func TestVerifyHostCertificate(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.certPurpose = CertificateTypeHost
	spec.principals = "server.example"
	data := buildTestCertificate(t, spec)

	if _, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeHost, "server.example")); err != nil {
		t.Fatalf("VerifyCertificate host: %v", err)
	}
}

func TestVerifyRejectsUnknownCriticalOption(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.critical = map[string]string{"unknown-option": "value"}
	data := buildTestCertificate(t, spec)

	_, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice"))
	if !errors.Is(err, ErrUnknownCriticalOption) {
		t.Fatalf("error = %v, want ErrUnknownCriticalOption", err)
	}
}

func TestVerifyRejectsEmptyValidPrincipals(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.principals = ""
	data := buildTestCertificate(t, spec)

	_, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice"))
	if !errors.Is(err, ErrEmptyValidPrincipals) {
		t.Fatalf("error = %v, want ErrEmptyValidPrincipals", err)
	}
}

func TestVerifyRequiresExactPrincipal(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.principals = "alice,bob"
	data := buildTestCertificate(t, spec)

	spec.principals = "ALICE"
	upperData := buildTestCertificate(t, spec)

	if _, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "carol")); !errors.Is(err, ErrPrincipalMismatch) {
		t.Fatalf("error = %v, want ErrPrincipalMismatch", err)
	}
	if _, err := VerifyCertificate(upperData, verifyOptionsFor(ca, CertificateTypeUser, "alice")); !errors.Is(err, ErrPrincipalMismatch) {
		t.Fatalf("case-insensitive match accepted: %v", err)
	}
}

func TestVerifySourceAddressCIDR(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.critical = map[string]string{"source-address": "10.0.0.0/8,2001:db8::/32"}
	data := buildTestCertificate(t, spec)

	for _, address := range []string{"10.1.2.3", "2001:db8::42"} {
		options := verifyOptionsFor(ca, CertificateTypeUser, "alice")
		options.SourceAddress = address
		if _, err := VerifyCertificate(data, options); err != nil {
			t.Fatalf("source address %s: %v", address, err)
		}
	}

	options := verifyOptionsFor(ca, CertificateTypeUser, "alice")
	options.SourceAddress = "192.168.1.10"
	if _, err := VerifyCertificate(data, options); !errors.Is(err, ErrSourceAddressMismatch) {
		t.Fatalf("mismatch error = %v, want ErrSourceAddressMismatch", err)
	}
}

func TestVerifyRejectsMissingSourceAddress(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.critical = map[string]string{"source-address": "10.0.0.0/8"}
	data := buildTestCertificate(t, spec)

	_, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice"))
	if !errors.Is(err, ErrSourceAddressRequired) {
		t.Fatalf("error = %v, want ErrSourceAddressRequired", err)
	}
}

func TestVerifyRejectsExpiredAndNotYetValidCertificates(t *testing.T) {
	ca := newEd25519CA(t)
	subject := newEd25519Subject(t)

	expired := defaultTestCert(subject, ca)
	expired.validAfter = uint64(testNowUnix - 7200)
	expired.validBefore = uint64(testNowUnix - 1)
	expiredData := buildTestCertificate(t, expired)
	if _, err := VerifyCertificate(expiredData, verifyOptionsFor(ca, CertificateTypeUser, "alice")); !errors.Is(err, ErrCertificateExpired) {
		t.Fatalf("expired error = %v, want ErrCertificateExpired", err)
	}

	notYetValid := defaultTestCert(subject, ca)
	notYetValid.validAfter = uint64(testNowUnix + 1)
	notYetValid.validBefore = uint64(testNowUnix + 3600)
	notYetData := buildTestCertificate(t, notYetValid)
	if _, err := VerifyCertificate(notYetData, verifyOptionsFor(ca, CertificateTypeUser, "alice")); !errors.Is(err, ErrCertificateNotYetValid) {
		t.Fatalf("not-yet-valid error = %v, want ErrCertificateNotYetValid", err)
	}
}

func TestVerifyEnforcesValidityDurationPolicy(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.validAfter = uint64(testNowUnix - 60)
	spec.validBefore = uint64(testNowUnix + 7200)
	data := buildTestCertificate(t, spec)

	options := verifyOptionsFor(ca, CertificateTypeUser, "alice")
	options.MaxValidity = time.Hour
	if _, err := VerifyCertificate(data, options); !errors.Is(err, ErrValidityPeriodTooLong) {
		t.Fatalf("error = %v, want ErrValidityPeriodTooLong", err)
	}
}

func TestVerifyRejectsUntrustedCA(t *testing.T) {
	trusted := newEd25519CA(t)
	untrusted := newEd25519CA(t)
	data := buildTestCertificate(t, defaultTestCert(newEd25519Subject(t), untrusted))

	_, err := VerifyCertificate(data, verifyOptionsFor(trusted, CertificateTypeUser, "alice"))
	if !errors.Is(err, ErrUntrustedCA) {
		t.Fatalf("error = %v, want ErrUntrustedCA", err)
	}
}

func TestVerifyRoleScopedTrustedCAs(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.certPurpose = CertificateTypeUser
	data := buildTestCertificate(t, spec)

	options := verifyOptionsFor(ca, CertificateTypeUser, "alice")
	options.UserCAs = nil
	options.HostCAs = []crypto.PublicKey{ca.publicKey}
	if _, err := VerifyCertificate(data, options); !errors.Is(err, ErrUntrustedCA) {
		t.Fatalf("user CA list accepted host-only trust: %v", err)
	}
}

func TestVerifyRejectsInvalidSignature(t *testing.T) {
	ca := newEd25519CA(t)
	data := buildTestCertificate(t, defaultTestCert(newEd25519Subject(t), ca))
	cert, err := ParseCertificate(data)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}
	cert.Nonce[0] ^= 0xff

	if err := cert.Verify(verifyOptionsFor(ca, CertificateTypeUser, "alice")); !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("error = %v, want ErrInvalidSignature", err)
	}
}

func TestVerifyUsesImmutableWireSnapshot(t *testing.T) {
	ca := newEd25519CA(t)
	data := buildTestCertificate(t, defaultTestCert(newEd25519Subject(t), ca))
	cert, err := ParseCertificate(data)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}

	cert.ValidPrincipals = []string{"mallory"}
	options := verifyOptionsFor(ca, CertificateTypeUser, "mallory")
	if err := cert.Verify(options); !errors.Is(err, ErrPrincipalMismatch) {
		t.Fatalf("mutated principal field was trusted: %v", err)
	}
}

func TestVerifyRejectsDeprecatedRSASHA1Signature(t *testing.T) {
	ca := newRSACA(t)
	spec := defaultTestCert(newRSAKey(t), ca)
	spec.certType = CertTypeRSASHA256
	spec.signatureAlgorithm = "ssh-rsa"
	data := buildTestCertificate(t, spec)

	_, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice"))
	if !errors.Is(err, ErrUnsupportedSignatureAlgorithm) {
		t.Fatalf("error = %v, want ErrUnsupportedSignatureAlgorithm", err)
	}
}

func TestVerifyRejectsInvalidSourceAddressOption(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.critical = map[string]string{"source-address": "not-a-cidr"}
	data := buildTestCertificate(t, spec)

	options := verifyOptionsFor(ca, CertificateTypeUser, "alice")
	options.SourceAddress = "10.0.0.1"
	_, err := VerifyCertificate(data, options)
	if !errors.Is(err, ErrInvalidCriticalOption) {
		t.Fatalf("error = %v, want ErrInvalidCriticalOption", err)
	}
}

func TestVerifyEmptyOrMalformedOptionTables(t *testing.T) {
	ca := newEd25519CA(t)

	t.Run("empty force-command", func(t *testing.T) {
		spec := defaultTestCert(newEd25519Subject(t), ca)
		spec.critical = map[string]string{"force-command": ""}
		data := buildTestCertificate(t, spec)
		if _, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice")); !errors.Is(err, ErrInvalidCriticalOption) {
			t.Fatalf("error = %v, want ErrInvalidCriticalOption", err)
		}
	})

	t.Run("non-empty verify-required", func(t *testing.T) {
		spec := defaultTestCert(newEd25519Subject(t), ca)
		spec.critical = map[string]string{"verify-required": "yes"}
		data := buildTestCertificate(t, spec)
		if _, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice")); !errors.Is(err, ErrInvalidCriticalOption) {
			t.Fatalf("error = %v, want ErrInvalidCriticalOption", err)
		}
	})

	t.Run("empty source-address entry", func(t *testing.T) {
		spec := defaultTestCert(newEd25519Subject(t), ca)
		spec.critical = map[string]string{"source-address": "10.0.0.0/8,"}
		data := buildTestCertificate(t, spec)
		options := verifyOptionsFor(ca, CertificateTypeUser, "alice")
		options.SourceAddress = "10.0.0.1"
		if _, err := VerifyCertificate(data, options); !errors.Is(err, ErrInvalidCriticalOption) {
			t.Fatalf("error = %v, want ErrInvalidCriticalOption", err)
		}
	})

	t.Run("supported options with empty extensions", func(t *testing.T) {
		spec := defaultTestCert(newEd25519Subject(t), ca)
		spec.critical = map[string]string{
			"force-command":   "uptime",
			"source-address":  "10.0.0.0/8",
			"verify-required": "",
		}
		spec.extensions = map[string]string{"permit-pty": ""}
		data := buildTestCertificate(t, spec)
		options := verifyOptionsFor(ca, CertificateTypeUser, "alice")
		options.SourceAddress = "10.0.0.1"
		if _, err := VerifyCertificate(data, options); err != nil {
			t.Fatalf("supported options rejected: %v", err)
		}
	})
}

func TestVerifyRequireSourceAddressPolicy(t *testing.T) {
	ca := newEd25519CA(t)
	data := buildTestCertificate(t, defaultTestCert(newEd25519Subject(t), ca))
	options := verifyOptionsFor(ca, CertificateTypeUser, "alice")
	options.RequireSourceAddress = true

	_, err := VerifyCertificate(data, options)
	if !errors.Is(err, ErrSourceAddressRequired) {
		t.Fatalf("error = %v, want ErrSourceAddressRequired", err)
	}
}

func TestVerifyRejectsEmptyPrincipalsBeforeCriticalParsing(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.principals = ""
	spec.critical = map[string]string{"source-address": "10.0.0.0/8"}
	data := buildTestCertificate(t, spec)

	options := verifyOptionsFor(ca, CertificateTypeUser, "alice")
	options.SourceAddress = "10.0.0.1"
	_, err := VerifyCertificate(data, options)
	if !errors.Is(err, ErrEmptyValidPrincipals) {
		t.Fatalf("error = %v, want ErrEmptyValidPrincipals", err)
	}
}

func TestVerifyRejectsPrincipalPrefixes(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.principals = "alice-admin"
	data := buildTestCertificate(t, spec)

	_, err := VerifyCertificate(data, verifyOptionsFor(ca, CertificateTypeUser, "alice"))
	if !errors.Is(err, ErrPrincipalMismatch) {
		t.Fatalf("error = %v, want ErrPrincipalMismatch", err)
	}
}

func TestVerifyOptionsAlias(t *testing.T) {
	ca := newEd25519CA(t)
	data := buildTestCertificate(t, defaultTestCert(newEd25519Subject(t), ca))
	var options VerifyConfig = verifyOptionsFor(ca, CertificateTypeUser, "alice")
	if _, err := VerifyCertificate(data, options); err != nil {
		t.Fatalf("VerifyCertificate with VerifyConfig: %v", err)
	}
}

func TestSourceAddressSupportsSingleAddressesAndIPv6CIDR(t *testing.T) {
	ca := newEd25519CA(t)
	spec := defaultTestCert(newEd25519Subject(t), ca)
	spec.critical = map[string]string{"source-address": "192.0.2.5,2001:db8::/48"}
	data := buildTestCertificate(t, spec)

	for _, address := range []string{"192.0.2.5", "2001:db8:0:1::1"} {
		options := verifyOptionsFor(ca, CertificateTypeUser, "alice")
		options.SourceAddress = address
		if _, err := VerifyCertificate(data, options); err != nil {
			t.Fatalf("source address %s: %v", address, err)
		}
	}
}

func TestCertificateHelpers(t *testing.T) {
	var nilCert *Certificate
	if nilCert.IsUser() || nilCert.IsHost() {
		t.Fatal("nil certificate reported a type")
	}
	if CertificateTypeUser.String() != "user" || CertificateTypeHost.String() != "host" {
		t.Fatal("certificate type string mismatch")
	}
	if strings.Contains(CertificateType(99).String(), "user") {
		t.Fatal("unknown type rendered as user")
	}
}
