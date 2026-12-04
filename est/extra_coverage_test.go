package est

import (
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"encoding/base64"
	"errors"
	"testing"
)

// printableSubjectDER builds a RawSubject whose CommonName uses
// PrintableString (tag 19) instead of the UTF8String (tag 12) produced by the
// standard library encoder, exercising semantic RDN comparison.
func printableSubjectDER(t *testing.T, name pkix.Name) []byte {
	t.Helper()
	cn, err := asn1.MarshalWithParams(name.CommonName, "printable")
	if err != nil {
		t.Fatalf("marshal printable CN: %v", err)
	}
	type atv struct {
		Type  asn1.ObjectIdentifier
		Value asn1.RawValue
	}
	type subjectInfo struct {
		Names [][]atv
	}
	var info subjectInfo
	info.Names = [][]atv{
		{{Type: asn1.ObjectIdentifier{2, 5, 4, 3}, Value: asn1.RawValue{FullBytes: cn}}},
	}
	outer, err := asn1.Marshal(info.Names)
	if err != nil {
		t.Fatalf("marshal rdn: %v", err)
	}
	return outer
}

func TestVerifySubjectSemanticEquality(t *testing.T) {
	f := newReenrollFixture(t)

	// Same CommonName content, different string tag: byte comparison fails but
	// semantic comparison must treat them as equal. Build a single-RDN cert so
	// the only difference is the string encoding tag.
	singleRDN := pkix.Name{CommonName: "device-007"}
	singleCert := selfSignedClientCert(t, &x509.Certificate{
		Subject:  singleRDN,
		DNSNames: f.cert.DNSNames,
	}, f.key)
	singleCert.RawSubject = printableSubjectDER(t, singleRDN)

	singleCSRDER := buildCSR(t, csrSpec{
		subject:   singleRDN,
		challenge: base64.StdEncoding.EncodeToString(f.tlsUnique),
		dnsNames:  f.cert.DNSNames,
		key:       f.key,
	})
	singleCSR, err := ParseCSR(singleCSRDER)
	if err != nil {
		t.Fatalf("ParseCSR single: %v", err)
	}
	if err := verifySubject(singleCSR, singleCert); err != nil {
		t.Fatalf("semantic subject comparison: %v", err)
	}

	// A genuinely different CN still fails after the semantic fallback.
	different := singleCert
	different.RawSubject = printableSubjectDER(t, pkix.Name{CommonName: "device-008"})
	if err := verifySubject(singleCSR, different); !errors.Is(err, ErrSubjectMismatch) {
		t.Fatalf("err = %v, want ErrSubjectMismatch", err)
	}
}

func TestDecodeDirectoryString(t *testing.T) {
	utf8, _ := asn1.MarshalWithParams("héllo", "utf8")
	printable, _ := asn1.MarshalWithParams("hello", "printable")
	ia5, _ := asn1.MarshalWithParams("hello", "ia5")

	var rawUTF8, rawPrintable, rawIA5 asn1.RawValue
	asn1.Unmarshal(utf8, &rawUTF8)
	asn1.Unmarshal(printable, &rawPrintable)
	asn1.Unmarshal(ia5, &rawIA5)

	cases := []struct {
		name string
		raw  asn1.RawValue
		want string
	}{
		{"utf8", rawUTF8, "héllo"},
		{"printable", rawPrintable, "hello"},
		{"ia5", rawIA5, "hello"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got, err := decodeDirectoryString(tc.raw)
			if err != nil || got != tc.want {
				t.Fatalf("got %q, err=%v; want %q", got, err, tc.want)
			}
		})
	}

	t.Run("bmp", func(t *testing.T) {
		// BMPString "AB": 00 41 00 42
		bmp := asn1.RawValue{Class: asn1.ClassUniversal, Tag: asn1.TagBMPString,
			Bytes: []byte{0x00, 0x41, 0x00, 0x42}}
		got, err := decodeDirectoryString(bmp)
		if err != nil || got != "AB" {
			t.Fatalf("bmp got %q, err=%v", got, err)
		}
	})

	t.Run("bmp odd length rejected", func(t *testing.T) {
		bmp := asn1.RawValue{Class: asn1.ClassUniversal, Tag: asn1.TagBMPString,
			Bytes: []byte{0x00, 0x41, 0x00}}
		if _, err := decodeDirectoryString(bmp); err == nil {
			t.Fatal("expected BMPString odd-length error")
		}
	})

	t.Run("unsupported tag", func(t *testing.T) {
		integer, _ := asn1.Marshal(7)
		var raw asn1.RawValue
		asn1.Unmarshal(integer, &raw)
		if _, err := decodeDirectoryString(raw); err == nil {
			t.Fatal("expected unsupported tag error")
		}
	})

	t.Run("non-universal class", func(t *testing.T) {
		raw := asn1.RawValue{Class: asn1.ClassContextSpecific, Tag: asn1.TagUTF8String}
		if _, err := decodeDirectoryString(raw); err == nil {
			t.Fatal("expected class error")
		}
	})
}

func TestRSAStrength(t *testing.T) {
	rsaKey := mustRSAKey(t)

	base := csrSpec{
		subject:   testSubject(),
		challenge: base64.StdEncoding.EncodeToString([]byte("tls-unique-finished-msg-1234")),
		dnsNames:  []string{"device-007.acme.example"},
		key:       rsaKey,
	}

	t.Run("rsa pkcs1 v1.5 accepted at equal hash tier", func(t *testing.T) {
		cert256 := selfSignedClientCert(t, &x509.Certificate{
			Subject:  testSubject(),
			DNSNames: []string{"device-007.acme.example"},
		}, rsaKey)
		spec := base
		spec.sigAlgo = x509.SHA256WithRSA
		csrDER := buildCSR(t, spec)
		csr, err := ParseCSR(csrDER)
		if err != nil {
			t.Fatalf("ParseCSR: %v", err)
		}
		if err := VerifyReenroll(ReenrollOptions{
			CSR: csr, ClientCertificate: cert256,
			TLSUnique: []byte("tls-unique-finished-msg-1234"),
		}); err != nil {
			t.Fatalf("VerifyReenroll: %v", err)
		}
	})

	// Exercise the unknown-algorithm baseline branch directly.
	if _, ok := signatureStrength(x509.UnknownSignatureAlgorithm); ok {
		t.Fatal("unknown algorithm must rank as weak")
	}

	t.Run("pss tiers via strength table", func(t *testing.T) {
		tiers := map[x509.SignatureAlgorithm]int{
			x509.SHA256WithRSAPSS: 2,
			x509.SHA384WithRSAPSS: 3,
			x509.SHA512WithRSAPSS: 4,
		}
		for algo, want := range tiers {
			got, ok := signatureStrength(algo)
			if !ok || got != want {
				t.Fatalf("%s: got (%d,%v), want tier %d", algo, got, ok, want)
			}
		}
		if pssStrength(x509.SHA256WithRSAPSS) >= pssStrength(x509.SHA512WithRSAPSS) {
			t.Fatal("PSS tiers must increase with hash strength")
		}
	})
}

func TestNilInputs(t *testing.T) {
	if _, err := ChallengePassword(nil); err == nil {
		t.Fatal("expected error for nil csr")
	}
	if err := VerifyReenroll(ReenrollOptions{}); err == nil {
		t.Fatal("expected error for empty reenroll options")
	}
	if err := VerifyReenroll(ReenrollOptions{
		CSR:               &x509.CertificateRequest{},
		ClientCertificate: nil,
	}); err == nil {
		t.Fatal("expected error for nil client certificate")
	}
}

func TestMalformedChallengePassword(t *testing.T) {
	key := mustECKey(t)
	// Hand-craft a CSR whose challengePassword carries an INTEGER instead of a
	// DirectoryString, which must be rejected as malformed.
	subjectDER, _ := asn1.Marshal(testSubject().ToRDNSequence())
	spkiDER, _ := x509.MarshalPKIXPublicKey(key.Public())
	integerDER, _ := asn1.Marshal(42)
	badAttrDER, _ := asn1.Marshal(Attribute{
		Type:   oidChallengePassword,
		Values: []asn1.RawValue{{FullBytes: integerDER}},
	})

	type tbsCertificationRequest struct {
		Version    int `asn1:"default:0"`
		Subject    asn1.RawValue
		SPKI       asn1.RawValue
		Attributes []asn1.RawValue `asn1:"tag:0"`
	}
	tbsDER, err := asn1.Marshal(tbsCertificationRequest{
		Subject:    asn1.RawValue{FullBytes: subjectDER},
		SPKI:       asn1.RawValue{FullBytes: spkiDER},
		Attributes: []asn1.RawValue{{FullBytes: badAttrDER}},
	})
	if err != nil {
		t.Fatalf("marshal tbs: %v", err)
	}
	signature := signTBS(t, key, x509.ECDSAWithSHA256, tbsDER)
	type certificationRequest struct {
		TBS       asn1.RawValue
		Algorithm algIdentifier
		Signature asn1.BitString
	}
	csrDER, err := asn1.Marshal(certificationRequest{
		TBS:       asn1.RawValue{FullBytes: tbsDER},
		Algorithm: algorithmIdentifier(t, x509.ECDSAWithSHA256),
		Signature: asn1.BitString{Bytes: signature, BitLength: len(signature) * 8},
	})
	if err != nil {
		t.Fatalf("marshal csr: %v", err)
	}
	csr, err := ParseCSR(csrDER)
	if err != nil {
		t.Fatalf("ParseCSR: %v", err)
	}
	if _, err := ChallengePassword(csr); !errors.Is(err, errMalformedChallengePassword) {
		t.Fatalf("err = %v, want malformed challenge", err)
	}
}

func TestSignatureStrengthTable(t *testing.T) {
	cases := map[x509.SignatureAlgorithm]int{
		x509.SHA256WithRSA:    2,
		x509.SHA384WithRSA:    3,
		x509.SHA512WithRSA:    4,
		x509.ECDSAWithSHA256:  2,
		x509.ECDSAWithSHA384:  3,
		x509.ECDSAWithSHA512:  4,
		x509.SHA256WithRSAPSS: 2,
		x509.SHA384WithRSAPSS: 3,
		x509.SHA512WithRSAPSS: 4,
		x509.PureEd25519:      5,
		x509.DSAWithSHA256:    2,
	}
	for algo, want := range cases {
		got, ok := signatureStrength(algo)
		if !ok || got != want {
			t.Fatalf("%s: got (%d,%v), want %d", algo, got, ok, want)
		}
	}
}
