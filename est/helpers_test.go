package est

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/sha512"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"hash"
	"io"
	"math/big"
	"net"
	"net/url"
	"testing"
	"time"
)

type csrSpec struct {
	subject   pkix.Name
	challenge string
	dnsNames  []string
	emails    []string
	ips       []net.IP
	uris      []*url.URL
	sigAlgo   x509.SignatureAlgorithm
	key       crypto.Signer
}

func buildCSR(t *testing.T, spec csrSpec) []byte {
	t.Helper()

	subjectDER, err := asn1.Marshal(spec.subject.ToRDNSequence())
	if err != nil {
		t.Fatalf("marshal subject: %v", err)
	}
	spkiDER, err := x509.MarshalPKIXPublicKey(spec.key.Public())
	if err != nil {
		t.Fatalf("marshal public key: %v", err)
	}

	var rawAttributes []asn1.RawValue

	if spec.challenge != "" {
		challengeDER, err := asn1.MarshalWithParams(spec.challenge, "utf8")
		if err != nil {
			t.Fatalf("marshal challenge: %v", err)
		}
		attrDER, err := asn1.Marshal(Attribute{
			Type: oidChallengePassword,
			Values: []asn1.RawValue{
				{FullBytes: challengeDER},
			},
		})
		if err != nil {
			t.Fatalf("marshal challenge attribute: %v", err)
		}
		rawAttributes = append(rawAttributes, asn1.RawValue{FullBytes: attrDER})
	}

	if len(spec.dnsNames)+len(spec.emails)+len(spec.ips)+len(spec.uris) > 0 {
		ext := sanExtension(t, spec)
		// extensionRequest: SEQUENCE { OID, SET { Extensions } }, where the SET
		// contains a SEQUENCE OF Extension (even when there is one extension).
		extBody, err := asn1.Marshal([]pkix.Extension{ext})
		if err != nil {
			t.Fatalf("marshal extensions: %v", err)
		}
		setDER, err := asn1.Marshal(asn1.RawValue{
			Class:      asn1.ClassUniversal,
			Tag:        asn1.TagSet,
			IsCompound: true,
			Bytes:      extBody,
		})
		if err != nil {
			t.Fatalf("marshal extension set: %v", err)
		}
		attrDER, err := asn1.Marshal(struct {
			Type asn1.ObjectIdentifier
			Set  asn1.RawValue
		}{Type: oidExtensionRequest, Set: asn1.RawValue{FullBytes: setDER}})
		if err != nil {
			t.Fatalf("marshal extensionRequest attribute: %v", err)
		}
		rawAttributes = append(rawAttributes, asn1.RawValue{FullBytes: attrDER})
	}

	type tbsCertificationRequest struct {
		Version    int `asn1:"default:0"`
		Subject    asn1.RawValue
		SPKI       asn1.RawValue
		Attributes []asn1.RawValue `asn1:"tag:0"`
	}

	tbsDER, err := asn1.Marshal(tbsCertificationRequest{
		Version:    0,
		Subject:    asn1.RawValue{FullBytes: subjectDER},
		SPKI:       asn1.RawValue{FullBytes: spkiDER},
		Attributes: rawAttributes,
	})
	if err != nil {
		t.Fatalf("marshal tbs: %v", err)
	}

	algo := spec.sigAlgo
	if algo == 0 {
		algo = defaultSignatureAlgorithm(spec.key)
	}
	signature := signTBS(t, spec.key, algo, tbsDER)

	type certificationRequest struct {
		TBS       asn1.RawValue
		Algorithm algIdentifier
		Signature asn1.BitString
	}
	csrDER, err := asn1.Marshal(certificationRequest{
		TBS:       asn1.RawValue{FullBytes: tbsDER},
		Algorithm: algorithmIdentifier(t, algo),
		Signature: asn1.BitString{Bytes: signature, BitLength: len(signature) * 8},
	})
	if err != nil {
		t.Fatalf("marshal csr: %v", err)
	}
	return csrDER
}

// sanExtension builds the subjectAltName extension by borrowing the standard
// library encoder through a throwaway CSR.
func sanExtension(t *testing.T, spec csrSpec) pkix.Extension {
	t.Helper()
	throwaway, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate throwaway key: %v", err)
	}
	der, err := x509.CreateCertificateRequest(rand.Reader, &x509.CertificateRequest{
		DNSNames:       spec.dnsNames,
		EmailAddresses: spec.emails,
		IPAddresses:    spec.ips,
		URIs:           spec.uris,
	}, throwaway)
	if err != nil {
		t.Fatalf("encode san: %v", err)
	}
	parsed, err := x509.ParseCertificateRequest(der)
	if err != nil {
		t.Fatalf("parse throwaway csr: %v", err)
	}
	for _, ext := range parsed.Extensions {
		if ext.Id.Equal(oidSubjectAltName) {
			return ext
		}
	}
	t.Fatal("subjectAltName extension not produced")
	return pkix.Extension{}
}

type algIdentifier struct {
	OID    asn1.ObjectIdentifier
	Params asn1.RawValue `asn1:"optional"`
}

var sigAlgorithmOID = map[x509.SignatureAlgorithm]asn1.ObjectIdentifier{
	x509.SHA1WithRSA:     {1, 2, 840, 113549, 1, 1, 5},
	x509.SHA256WithRSA:   {1, 2, 840, 113549, 1, 1, 11},
	x509.SHA384WithRSA:   {1, 2, 840, 113549, 1, 1, 12},
	x509.SHA512WithRSA:   {1, 2, 840, 113549, 1, 1, 13},
	x509.ECDSAWithSHA1:   {1, 2, 840, 10045, 4, 3, 1},
	x509.ECDSAWithSHA256: {1, 2, 840, 10045, 4, 3, 2},
	x509.ECDSAWithSHA384: {1, 2, 840, 10045, 4, 3, 3},
	x509.ECDSAWithSHA512: {1, 2, 840, 10045, 4, 3, 4},
	x509.PureEd25519:     {1, 3, 101, 112},
}

var sigAlgorithmHash = map[x509.SignatureAlgorithm]crypto.Hash{
	x509.SHA1WithRSA:     crypto.SHA1,
	x509.SHA256WithRSA:   crypto.SHA256,
	x509.SHA384WithRSA:   crypto.SHA384,
	x509.SHA512WithRSA:   crypto.SHA512,
	x509.ECDSAWithSHA1:   crypto.SHA1,
	x509.ECDSAWithSHA256: crypto.SHA256,
	x509.ECDSAWithSHA384: crypto.SHA384,
	x509.ECDSAWithSHA512: crypto.SHA512,
}

func defaultSignatureAlgorithm(key crypto.Signer) x509.SignatureAlgorithm {
	switch key.Public().(type) {
	case *rsa.PublicKey:
		return x509.SHA256WithRSA
	case *ecdsa.PublicKey:
		return x509.ECDSAWithSHA256
	case ed25519.PublicKey:
		return x509.PureEd25519
	default:
		return x509.UnknownSignatureAlgorithm
	}
}

func algorithmIdentifier(t *testing.T, algo x509.SignatureAlgorithm) algIdentifier {
	id := algIdentifier{OID: sigAlgorithmOID[algo]}
	switch algo {
	case x509.SHA1WithRSA, x509.SHA256WithRSA,
		x509.SHA384WithRSA, x509.SHA512WithRSA:
		id.Params = asn1.NullRawValue
	}
	return id
}

func signTBS(t *testing.T, key crypto.Signer, algo x509.SignatureAlgorithm, tbs []byte) []byte {
	t.Helper()

	if algo == x509.PureEd25519 {
		edKey, ok := key.(ed25519.PrivateKey)
		if !ok {
			t.Fatalf("ed25519 signature requires ed25519 key, got %T", key)
		}
		return ed25519.Sign(edKey, tbs)
	}

	h := newHash(t, sigAlgorithmHash[algo])
	h.Write(tbs)
	digest := h.Sum(nil)

	switch priv := key.(type) {
	case *rsa.PrivateKey:
		sig, err := rsa.SignPKCS1v15(rand.Reader, priv, sigAlgorithmHash[algo], digest)
		if err != nil {
			t.Fatalf("rsa sign: %v", err)
		}
		return sig
	case *ecdsa.PrivateKey:
		sig, err := ecdsa.SignASN1(rand.Reader, priv, digest)
		if err != nil {
			t.Fatalf("ecdsa sign: %v", err)
		}
		return sig
	default:
		t.Fatalf("unsupported signer %T", key)
		return nil
	}
}

func newHash(t *testing.T, h crypto.Hash) hash.Hash {
	t.Helper()
	switch h {
	case crypto.SHA1:
		return crypto.SHA1.New()
	case crypto.SHA256:
		return sha256.New()
	case crypto.SHA384:
		return sha512.New384()
	case crypto.SHA512:
		return sha512.New()
	default:
		t.Fatalf("unsupported hash %v", h)
		return nil
	}
}

func mustRSAKey(t *testing.T) *rsa.PrivateKey {
	t.Helper()
	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatalf("generate rsa key: %v", err)
	}
	return key
}

func mustECKey(t *testing.T) *ecdsa.PrivateKey {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate ecdsa key: %v", err)
	}
	return key
}

func selfSignedClientCert(t *testing.T, template *x509.Certificate, key crypto.Signer) *x509.Certificate {
	t.Helper()
	template.SerialNumber = big.NewInt(42)
	template.NotBefore = time.Now().Add(-time.Hour)
	template.NotAfter = time.Now().Add(24 * time.Hour)
	template.BasicConstraintsValid = true
	template.KeyUsage = x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment
	template.ExtKeyUsage = []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}

	der, err := x509.CreateCertificate(rand.Reader, template, template, key.Public(), key)
	if err != nil {
		t.Fatalf("create client certificate: %v", err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatalf("parse client certificate: %v", err)
	}
	return cert
}

func mustURI(t *testing.T, raw string) *url.URL {
	t.Helper()
	parsed, err := url.Parse(raw)
	if err != nil {
		t.Fatalf("parse uri %q: %v", raw, err)
	}
	return parsed
}

// deterministic reader is unnecessary; crypto/rand is always used via io.Reader.
var _ io.Reader = rand.Reader
