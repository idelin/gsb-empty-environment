package est

import (
	"crypto/ecdsa"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/base64"
	"errors"
	"net"
	"net/url"
	"testing"
)

type reenrollFixture struct {
	key       *ecdsa.PrivateKey
	tlsUnique []byte
	subject   pkix.Name
	cert      *x509.Certificate
}

func newReenrollFixture(t *testing.T) reenrollFixture {
	t.Helper()
	key := mustECKey(t)
	subject := pkix.Name{
		Country:            []string{"CN"},
		Organization:       []string{"Acme"},
		OrganizationalUnit: []string{"Devices"},
		CommonName:         "device-007",
	}
	tlsUnique := []byte("tls-unique-finished-msg-1234")
	cert := selfSignedClientCert(t, &x509.Certificate{
		Subject:        subject,
		DNSNames:       []string{"device-007.acme.example", "device-007.internal"},
		EmailAddresses: []string{"device-007@acme.example"},
		IPAddresses:    []net.IP{net.IPv4(10, 20, 30, 40)},
		URIs:           []*url.URL{mustURI(t, "spiffe://acme.example/device/007")},
	}, key)

	return reenrollFixture{key: key, tlsUnique: tlsUnique, subject: subject, cert: cert}
}

func validReenrollSpec(t *testing.T, f reenrollFixture, overrides ...func(*csrSpec)) csrSpec {
	spec := csrSpec{
		subject:   f.subject,
		challenge: base64.StdEncoding.EncodeToString(f.tlsUnique),
		dnsNames:  []string{"device-007.acme.example", "device-007.internal"},
		emails:    []string{"device-007@acme.example"},
		ips:       []net.IP{net.IPv4(10, 20, 30, 40)},
		uris:      []*url.URL{mustURI(t, "spiffe://acme.example/device/007")},
		key:       f.key,
	}
	for _, override := range overrides {
		override(&spec)
	}
	return spec
}

func verifyFixture(t *testing.T, f reenrollFixture, spec csrSpec) error {
	t.Helper()
	csrDER := buildCSR(t, spec)
	csr, err := ParseCSR(csrDER)
	if err != nil {
		t.Fatalf("ParseCSR: %v", err)
	}
	return VerifyReenroll(ReenrollOptions{
		CSR:               csr,
		ClientCertificate: f.cert,
		TLSUnique:         f.tlsUnique,
	})
}

func TestVerifyReenrollAcceptsIdenticalIdentity(t *testing.T) {
	f := newReenrollFixture(t)
	if err := verifyFixture(t, f, validReenrollSpec(t, f)); err != nil {
		t.Fatalf("VerifyReenroll: %v", err)
	}

	t.Run("allows dropping SANs", func(t *testing.T) {
		spec := validReenrollSpec(t, f, func(s *csrSpec) {
			s.dnsNames = []string{"device-007.acme.example"}
			s.emails = nil
			s.ips = nil
			s.uris = nil
		})
		if err := verifyFixture(t, f, spec); err != nil {
			t.Fatalf("VerifyReenroll with reduced SANs: %v", err)
		}
	})
}

func TestVerifyReenrollBlocksSubjectTampering(t *testing.T) {
	f := newReenrollFixture(t)
	tampered := validReenrollSpec(t, f, func(s *csrSpec) {
		s.subject.CommonName = "device-008"
	})
	err := verifyFixture(t, f, tampered)
	if !errors.Is(err, ErrSubjectMismatch) {
		t.Fatalf("err = %v, want ErrSubjectMismatch", err)
	}
}

func TestVerifyReenrollBlocksUnauthorizedSANs(t *testing.T) {
	f := newReenrollFixture(t)

	t.Run("new DNS name", func(t *testing.T) {
		spec := validReenrollSpec(t, f, func(s *csrSpec) {
			s.dnsNames = append(s.dnsNames, "attacker.acme.example")
		})
		if err := verifyFixture(t, f, spec); !errors.Is(err, ErrUnauthorizedSAN) {
			t.Fatalf("err = %v, want ErrUnauthorizedSAN", err)
		}
	})

	t.Run("new email", func(t *testing.T) {
		spec := validReenrollSpec(t, f, func(s *csrSpec) {
			s.emails = append(s.emails, "attacker@acme.example")
		})
		if err := verifyFixture(t, f, spec); !errors.Is(err, ErrUnauthorizedSAN) {
			t.Fatalf("err = %v, want ErrUnauthorizedSAN", err)
		}
	})

	t.Run("new IP", func(t *testing.T) {
		spec := validReenrollSpec(t, f, func(s *csrSpec) {
			s.ips = append(s.ips, net.IPv4(192, 168, 99, 99))
		})
		if err := verifyFixture(t, f, spec); !errors.Is(err, ErrUnauthorizedSAN) {
			t.Fatalf("err = %v, want ErrUnauthorizedSAN", err)
		}
	})

	t.Run("new URI", func(t *testing.T) {
		spec := validReenrollSpec(t, f, func(s *csrSpec) {
			s.uris = append(s.uris, mustURI(t, "spiffe://acme.example/device/attacker"))
		})
		if err := verifyFixture(t, f, spec); !errors.Is(err, ErrUnauthorizedSAN) {
			t.Fatalf("err = %v, want ErrUnauthorizedSAN", err)
		}
	})
}

func TestVerifyReenrollBlocksMissingChannelBinding(t *testing.T) {
	f := newReenrollFixture(t)

	t.Run("empty tls unique", func(t *testing.T) {
		csrDER := buildCSR(t, validReenrollSpec(t, f))
		csr, err := ParseCSR(csrDER)
		if err != nil {
			t.Fatalf("ParseCSR: %v", err)
		}
		err = VerifyReenroll(ReenrollOptions{
			CSR:               csr,
			ClientCertificate: f.cert,
			TLSUnique:         nil,
		})
		if !errors.Is(err, ErrEmptyChannelBinding) {
			t.Fatalf("err = %v, want ErrEmptyChannelBinding", err)
		}
	})

	t.Run("mismatched tls unique", func(t *testing.T) {
		spec := validReenrollSpec(t, f)
		csrDER := buildCSR(t, spec)
		csr, err := ParseCSR(csrDER)
		if err != nil {
			t.Fatalf("ParseCSR: %v", err)
		}
		err = VerifyReenroll(ReenrollOptions{
			CSR:               csr,
			ClientCertificate: f.cert,
			TLSUnique:         []byte("mitm-session-finished-msg-9999"),
		})
		if !errors.Is(err, ErrChannelBindingMismatch) {
			t.Fatalf("err = %v, want ErrChannelBindingMismatch", err)
		}
	})

	t.Run("missing challenge password", func(t *testing.T) {
		spec := validReenrollSpec(t, f, func(s *csrSpec) {
			s.challenge = ""
		})
		err := verifyFixture(t, f, spec)
		if !errors.Is(err, ErrNoChallengePassword) {
			t.Fatalf("err = %v, want ErrNoChallengePassword", err)
		}
	})
}

func TestVerifyReenrollBlocksSignatureDowngrade(t *testing.T) {
	f := newReenrollFixture(t)

	t.Run("sha384 cert to sha256 csr", func(t *testing.T) {
		strongCert := selfSignedClientCert(t, &x509.Certificate{
			Subject:            f.subject,
			DNSNames:           f.cert.DNSNames,
			SignatureAlgorithm: x509.ECDSAWithSHA384,
		}, f.key)

		csrDER := buildCSR(t, validReenrollSpec(t, f))
		csr, err := ParseCSR(csrDER)
		if err != nil {
			t.Fatalf("ParseCSR: %v", err)
		}
		err = VerifyReenroll(ReenrollOptions{
			CSR:               csr,
			ClientCertificate: strongCert,
			TLSUnique:         f.tlsUnique,
		})
		if !errors.Is(err, ErrSignatureDowngrade) {
			t.Fatalf("err = %v, want ErrSignatureDowngrade", err)
		}
	})

	t.Run("sha1 csr is weak", func(t *testing.T) {
		rsaKey := mustRSAKey(t)
		rsaCert := selfSignedClientCert(t, &x509.Certificate{
			Subject:        f.subject,
			DNSNames:       f.cert.DNSNames,
			EmailAddresses: f.cert.EmailAddresses,
			IPAddresses:    f.cert.IPAddresses,
			URIs:           f.cert.URIs,
		}, rsaKey)
		spec := csrSpec{
			subject:   f.subject,
			challenge: base64.StdEncoding.EncodeToString(f.tlsUnique),
			dnsNames:  f.cert.DNSNames,
			emails:    f.cert.EmailAddresses,
			ips:       f.cert.IPAddresses,
			uris:      f.cert.URIs,
			sigAlgo:   x509.SHA1WithRSA,
			key:       rsaKey,
		}
		csrDER := buildCSR(t, spec)
		csr, err := ParseCSR(csrDER)
		if err != nil {
			t.Fatalf("ParseCSR: %v", err)
		}
		err = VerifyReenroll(ReenrollOptions{
			CSR:               csr,
			ClientCertificate: rsaCert,
			TLSUnique:         f.tlsUnique,
		})
		if !errors.Is(err, ErrWeakSignature) {
			t.Fatalf("err = %v, want ErrWeakSignature", err)
		}
	})

	t.Run("equal or stronger algorithm accepted", func(t *testing.T) {
		spec := validReenrollSpec(t, f, func(s *csrSpec) {
			s.sigAlgo = x509.ECDSAWithSHA384
		})
		if err := verifyFixture(t, f, spec); err != nil {
			t.Fatalf("VerifyReenroll sha384: %v", err)
		}
	})
}

func TestVerifyReenrollBlocksTamperedCSR(t *testing.T) {
	f := newReenrollFixture(t)
	csrDER := buildCSR(t, validReenrollSpec(t, f))

	// Flip a byte inside the signed TBS payload so the self-signature fails.
	tampered := append([]byte(nil), csrDER...)
	tampered[10] ^= 0x01
	csr, err := ParseCSRWithoutCheck(tampered)
	if err != nil {
		t.Fatalf("ParseCSRWithoutCheck: %v", err)
	}
	err = VerifyReenroll(ReenrollOptions{
		CSR:               csr,
		ClientCertificate: f.cert,
		TLSUnique:         f.tlsUnique,
	})
	if !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("err = %v, want ErrInvalidSignature", err)
	}
}

func TestVerifyReenrollJoinsMultipleViolations(t *testing.T) {
	f := newReenrollFixture(t)
	spec := validReenrollSpec(t, f, func(s *csrSpec) {
		s.subject.CommonName = "device-008"
		s.dnsNames = append(s.dnsNames, "attacker.acme.example")
	})
	err := verifyFixture(t, f, spec)
	if !errors.Is(err, ErrSubjectMismatch) || !errors.Is(err, ErrUnauthorizedSAN) {
		t.Fatalf("err = %v, want both subject and SAN violations", err)
	}
}

// ParseCSRWithoutCheck parses DER without the signature verification performed
// by ParseCSR, so tampered requests can reach the reenroll checks.
func ParseCSRWithoutCheck(der []byte) (*x509.CertificateRequest, error) {
	return x509.ParseCertificateRequest(der)
}
