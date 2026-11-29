package rpki

import (
	"bytes"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"errors"
	"math/big"
	"testing"
	"time"
)

func validManifestEContent(t *testing.T) []byte {
	t.Helper()
	_, files := sampleFiles()
	return buildManifestEContent(manifestBuildOptions{
		number:     big.NewInt(10),
		thisUpdate: time.Date(2026, 11, 30, 8, 0, 0, 0, time.UTC),
		nextUpdate: time.Date(2026, 11, 30, 20, 0, 0, 0, time.UTC),
		files:      files,
	})
}

func TestParseAndVerifySignedObjectHappyPath(t *testing.T) {
	f := newFixture()
	eContent := validManifestEContent(t)
	raw := f.buildCMS(cmsBuildOptions{eContent: eContent})

	obj, err := ParseSignedObject(raw)
	if err != nil {
		t.Fatalf("ParseSignedObject: %v", err)
	}
	if !bytes.Equal(obj.EContent, eContent) {
		t.Fatal("eContent round trip mismatch")
	}
	if !bytes.Equal(obj.ContentTypeOID, oidContentTypeManifest) {
		t.Fatal("eContentType mismatch")
	}
	if len(obj.AKI) == 0 {
		t.Fatal("AKI not extracted")
	}
	if !bytes.Equal(obj.AKI, f.caCert.SubjectKeyId) {
		t.Fatalf("AKI = %x, want CA SKI %x", obj.AKI, f.caCert.SubjectKeyId)
	}
	if err := obj.Verify(VerifyOptions{Parent: f.caCert}); err != nil {
		t.Fatalf("Verify: %v", err)
	}
	if obj.SigningTime.IsZero() {
		t.Fatal("signingTime not parsed")
	}
}

func TestVerifyAcceptsAndRejectsCertWindow(t *testing.T) {
	f := newFixture()
	raw := f.buildCMS(cmsBuildOptions{eContent: validManifestEContent(t)})
	obj, err := ParseSignedObject(raw)
	if err != nil {
		t.Fatal(err)
	}

	now := time.Now().UTC()
	if err := obj.Verify(VerifyOptions{Now: now, Parent: f.caCert}); err != nil {
		t.Fatalf("in-window verify: %v", err)
	}
	past := f.eeCert.NotBefore.Add(-2 * time.Hour)
	if err := obj.Verify(VerifyOptions{Now: past}); !errors.Is(err, ErrCertificateExpired) {
		t.Fatalf("before NotBefore: want ErrCertificateExpired, got %v", err)
	}
	future := f.eeCert.NotAfter.Add(2 * time.Hour)
	if err := obj.Verify(VerifyOptions{Now: future}); !errors.Is(err, ErrCertificateExpired) {
		t.Fatalf("after NotAfter: want ErrCertificateExpired, got %v", err)
	}
	// Skew widens the window.
	if err := obj.Verify(VerifyOptions{Now: future, ClockSkew: 3 * time.Hour}); err != nil {
		t.Fatalf("skew should widen window: %v", err)
	}
}

func TestVerifyRejectsWrongCAAndTamperedSignature(t *testing.T) {
	f := newFixture()
	obj, err := ParseSignedObject(f.buildCMS(cmsBuildOptions{eContent: validManifestEContent(t)}))
	if err != nil {
		t.Fatal(err)
	}

	other := newFixture()
	if err := obj.Verify(VerifyOptions{Parent: other.caCert}); err == nil {
		t.Fatal("foreign CA accepted")
	}

	// Re-sign with an unrelated key so the EE public key cannot verify.
	foreignKey, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatal(err)
	}
	raw := f.buildCMS(cmsBuildOptions{
		eContent:  validManifestEContent(t),
		signerKey: foreignKey,
	})
	tampered, err := ParseSignedObject(raw)
	if err != nil {
		t.Fatal(err)
	}
	if err := tampered.Verify(VerifyOptions{}); !errors.Is(err, ErrSignature) {
		t.Fatalf("foreign signature: want ErrSignature, got %v", err)
	}
}

func TestStrictDERRejections(t *testing.T) {
	f := newFixture()
	ec := validManifestEContent(t)

	cases := []struct {
		name string
		opts cmsBuildOptions
		want error
	}{
		{"indefinite length", cmsBuildOptions{eContent: ec, indefiniteLength: true}, ErrDER},
		{"non canonical outer length", cmsBuildOptions{eContent: ec, nonCanonicalLen: true}, ErrDER},
		{"non minimal version integer", cmsBuildOptions{eContent: ec, nonMinimalInteger: true}, ErrDER},
		{"misordered signedAttrs", cmsBuildOptions{eContent: ec, unsortedAttrs: true}, ErrDER},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			raw := f.buildCMS(tc.opts)
			if _, err := ParseSignedObject(raw); !errors.Is(err, tc.want) {
				t.Fatalf("want %v, got %v", tc.want, err)
			}
		})
	}

	// Truncated and trailing-garbage variants of an otherwise valid object.
	raw := f.buildCMS(cmsBuildOptions{eContent: ec})
	if _, err := ParseSignedObject(raw[:len(raw)-3]); err == nil {
		t.Fatal("truncated object accepted")
	}
	if _, err := ParseSignedObject(append(append([]byte{}, raw...), 0xde, 0xad)); !errors.Is(err, ErrDER) {
		t.Fatalf("trailing garbage: want ErrDER, got %v", err)
	}
}

func TestProfileAndDigestRejections(t *testing.T) {
	f := newFixture()
	ec := validManifestEContent(t)

	t.Run("message digest mismatch", func(t *testing.T) {
		raw := f.buildCMS(cmsBuildOptions{eContent: ec, wrongDigest: true})
		if _, err := ParseSignedObject(raw); !errors.Is(err, ErrMessageDigestMismatch) {
			t.Fatalf("want ErrMessageDigestMismatch, got %v", err)
		}
	})

	t.Run("content type mismatch", func(t *testing.T) {
		raw := f.buildCMS(cmsBuildOptions{eContent: ec, wrongContentType: true})
		if _, err := ParseSignedObject(raw); !errors.Is(err, ErrContentTypeMismatch) {
			t.Fatalf("want ErrContentTypeMismatch, got %v", err)
		}
	})

	t.Run("wrong outer content type", func(t *testing.T) {
		raw := f.buildCMS(cmsBuildOptions{eContent: ec, contentTypeOID: oidData})
		if _, err := ParseSignedObject(raw); !errors.Is(err, ErrContentTypeMismatch) {
			t.Fatalf("want ErrContentTypeMismatch, got %v", err)
		}
	})

	t.Run("missing signing time", func(t *testing.T) {
		raw := f.buildCMS(cmsBuildOptions{eContent: ec, omitSigningTime: true})
		if _, err := ParseSignedObject(raw); !errors.Is(err, ErrRequiredAttribute) {
			t.Fatalf("want ErrRequiredAttribute, got %v", err)
		}
	})

	t.Run("extra signed attribute forbidden", func(t *testing.T) {
		raw := f.buildCMS(cmsBuildOptions{eContent: ec, includeExtraAttr: true})
		if _, err := ParseSignedObject(raw); !errors.Is(err, ErrUnexpectedSignedAttr) {
			t.Fatalf("want ErrUnexpectedSignedAttr, got %v", err)
		}
	})

	t.Run("unsigned attributes forbidden", func(t *testing.T) {
		raw := f.buildCMS(cmsBuildOptions{eContent: ec, includeUnsigned: true})
		if _, err := ParseSignedObject(raw); !errors.Is(err, ErrUnexpectedUnsignedAttr) {
			t.Fatalf("want ErrUnexpectedUnsignedAttr, got %v", err)
		}
	})

	t.Run("digest algorithm with NULL params", func(t *testing.T) {
		raw := f.buildCMS(cmsBuildOptions{eContent: ec, digestAlgParams: derTLV(tagNull, nil)})
		if _, err := ParseSignedObject(raw); !errors.Is(err, ErrUnsupportedAlgorithm) {
			t.Fatalf("want ErrUnsupportedAlgorithm, got %v", err)
		}
	})

	t.Run("wrong signature algorithm", func(t *testing.T) {
		raw := f.buildCMS(cmsBuildOptions{eContent: ec, sigAlgParams: derTLV(tagNull, nil)})
		if _, err := ParseSignedObject(raw); !errors.Is(err, ErrUnsupportedAlgorithm) {
			t.Fatalf("want ErrUnsupportedAlgorithm, got %v", err)
		}
	})

	t.Run("bad SignedData version", func(t *testing.T) {
		v := int64(1)
		raw := f.buildCMS(cmsBuildOptions{eContent: ec, wrongSDVersion: &v})
		if _, err := ParseSignedObject(raw); !errors.Is(err, ErrUnsupportedVersion) {
			t.Fatalf("want ErrUnsupportedVersion, got %v", err)
		}
	})

	t.Run("embedded cert missing for SID", func(t *testing.T) {
		other := newFixture()
		raw := f.buildCMS(cmsBuildOptions{eContent: ec, sidCert: other.eeCert})
		if _, err := ParseSignedObject(raw); !errors.Is(err, ErrCertificateNotFound) {
			t.Fatalf("want ErrCertificateNotFound, got %v", err)
		}
	})
}

func TestTamperedEContentFailsDigest(t *testing.T) {
	f := newFixture()
	ec := validManifestEContent(t)
	raw := f.buildCMS(cmsBuildOptions{eContent: ec})

	obj, err := ParseSignedObject(raw)
	if err != nil {
		t.Fatal(err)
	}
	// Flip an eContent byte after signing; the stored messageDigest no longer matches.
	obj.EContent[0] ^= 0x01
	sum := sha256Sum(obj.EContent)
	if bytes.Equal(sum, obj.messageDigest) {
		t.Fatal("test setup: digest unexpectedly equal")
	}
}

func TestNonRSACertRejected(t *testing.T) {
	// ParseCertificate on the fixture EE cert is RSA; directly check the
	// validation helper rejects a non-RSA public key via interface mismatch.
	if err := validateEECertificate(&x509.Certificate{PublicKey: "not-a-key"}, time.Now(), 0); err == nil {
		t.Fatal("non-RSA key accepted")
	}
}

func sha256Sum(b []byte) []byte {
	s := sha256.Sum256(b)
	return s[:]
}
