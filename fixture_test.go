package certverify

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/sha512"
	"encoding/binary"
	"math/big"
	"strings"
	"testing"
	"time"
)

const (
	testNowUnix     = int64(1700000000)
	testValidAfter  = uint64(testNowUnix - 60)
	testValidBefore = uint64(testNowUnix + 3600)
)

func testNow() time.Time {
	return time.Unix(testNowUnix, 0).UTC()
}

var testNonce = []byte("0123456789abcdef")

type testCA struct {
	publicKey  crypto.PublicKey
	privateKey crypto.PrivateKey
}

func newEd25519CA(t *testing.T) *testCA {
	t.Helper()
	publicKey, privateKey, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatalf("generate Ed25519 CA: %v", err)
	}
	return &testCA{publicKey: publicKey, privateKey: privateKey}
}

func newECDSAKey(t *testing.T) (*ecdsa.PublicKey, *ecdsa.PrivateKey) {
	t.Helper()
	privateKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate ECDSA key: %v", err)
	}
	return &privateKey.PublicKey, privateKey
}

func newECDSACA(t *testing.T) *testCA {
	t.Helper()
	publicKey, privateKey := newECDSAKey(t)
	return &testCA{publicKey: publicKey, privateKey: privateKey}
}

func newRSACA(t *testing.T) *testCA {
	t.Helper()
	privateKey, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatalf("generate RSA CA: %v", err)
	}
	return &testCA{publicKey: &privateKey.PublicKey, privateKey: privateKey}
}

func newEd25519Subject(t *testing.T) ed25519.PublicKey {
	t.Helper()
	publicKey, _, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatalf("generate Ed25519 subject key: %v", err)
	}
	return publicKey
}

func newRSAKey(t *testing.T) *rsa.PublicKey {
	t.Helper()
	privateKey, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatalf("generate RSA subject key: %v", err)
	}
	return &privateKey.PublicKey
}

func publicKeyBlob(key crypto.PublicKey) []byte {
	switch k := key.(type) {
	case ed25519.PublicKey:
		var out []byte
		out = appendString(out, []byte(KeyTypeEd25519))
		return appendString(out, k)
	case *ecdsa.PublicKey:
		var out []byte
		out = appendString(out, []byte(KeyTypeECDSA))
		out = appendString(out, []byte("nistp256"))
		return appendString(out, elliptic.Marshal(k.Curve, k.X, k.Y))
	case *rsa.PublicKey:
		var out []byte
		out = appendString(out, []byte(KeyTypeRSA))
		out = appendMPInt(out, big.NewInt(int64(k.E)))
		return appendMPInt(out, k.N)
	default:
		panic("unsupported test public key")
	}
}

func subjectKeyFields(key crypto.PublicKey) []byte {
	switch k := key.(type) {
	case ed25519.PublicKey:
		return appendString(nil, k)
	case *ecdsa.PublicKey:
		var out []byte
		out = appendString(out, []byte("nistp256"))
		return appendString(out, elliptic.Marshal(k.Curve, k.X, k.Y))
	case *rsa.PublicKey:
		var out []byte
		out = appendMPInt(out, big.NewInt(int64(k.E)))
		return appendMPInt(out, k.N)
	default:
		panic("unsupported test public key")
	}
}

func appendMPInt(dst []byte, value *big.Int) []byte {
	if value.Sign() < 0 {
		panic("negative test mpint")
	}
	raw := value.Bytes()
	if len(raw) == 0 {
		return appendString(dst, nil)
	}
	if raw[0]&0x80 != 0 {
		raw = append([]byte{0}, raw...)
	}
	return appendString(dst, raw)
}

func encodeOptions(options map[string]string) []byte {
	if len(options) == 0 {
		return nil
	}
	names := make([]string, 0, len(options))
	for name := range options {
		names = append(names, name)
	}
	sortStrings(names)

	var out []byte
	for _, name := range names {
		out = appendString(out, []byte(name))
		out = appendString(out, []byte(options[name]))
	}
	return out
}

func sortStrings(values []string) {
	for i := 1; i < len(values); i++ {
		for j := i; j > 0 && values[j] < values[j-1]; j-- {
			values[j], values[j-1] = values[j-1], values[j]
		}
	}
}

type testCertSpec struct {
	subjectKey         crypto.PublicKey
	ca                 *testCA
	certType           string
	serial             uint64
	certPurpose        CertificateType
	keyID              string
	principals         string
	critical           map[string]string
	criticalRaw        []byte
	extensions         map[string]string
	reserved           []byte
	validAfter         uint64
	validBefore        uint64
	nonce              []byte
	signatureAlgorithm string
	ecdsaDER           bool
}

func defaultTestCert(subjectKey crypto.PublicKey, ca *testCA) testCertSpec {
	return testCertSpec{
		subjectKey:  subjectKey,
		ca:          ca,
		serial:      42,
		certPurpose: CertificateTypeUser,
		keyID:       "test-key",
		principals:  "alice",
		validAfter:  testValidAfter,
		validBefore: testValidBefore,
		nonce:       testNonce,
	}
}

func buildTestCertificate(t *testing.T, spec testCertSpec) []byte {
	t.Helper()
	if spec.subjectKey == nil || spec.ca == nil {
		t.Fatal("test certificate requires subject key and CA")
	}

	certType := spec.certType
	if certType == "" {
		switch spec.subjectKey.(type) {
		case ed25519.PublicKey:
			certType = CertTypeEd25519
		case *ecdsa.PublicKey:
			certType = CertTypeECDSA
		case *rsa.PublicKey:
			certType = CertTypeRSASHA256
		default:
			t.Fatal("unsupported subject key")
		}
	}

	criticalRaw := spec.criticalRaw
	if criticalRaw == nil {
		criticalRaw = encodeOptions(spec.critical)
	}

	var signed []byte
	signed = appendString(signed, []byte(certType))
	signed = appendString(signed, spec.nonce)
	signed = append(signed, subjectKeyFields(spec.subjectKey)...)
	signed = appendUint64(signed, spec.serial)
	signed = appendUint32(signed, uint32(spec.certPurpose))
	signed = appendString(signed, []byte(spec.keyID))
	signed = appendString(signed, encodePrincipals(spec.principals))
	signed = appendUint64(signed, spec.validAfter)
	signed = appendUint64(signed, spec.validBefore)
	signed = appendString(signed, criticalRaw)
	signed = appendString(signed, encodeOptions(spec.extensions))
	signed = appendString(signed, spec.reserved)
	signed = appendString(signed, publicKeyBlob(spec.ca.publicKey))

	signatureAlgorithm := spec.signatureAlgorithm
	if signatureAlgorithm == "" {
		signatureAlgorithm = defaultSignatureAlgorithm(spec.ca.publicKey)
	}
	signature := signTestData(t, spec.ca.privateKey, signatureAlgorithm, signed, spec.ecdsaDER)

	var signatureBlob []byte
	signatureBlob = appendString(signatureBlob, []byte(signatureAlgorithm))
	signatureBlob = appendString(signatureBlob, signature)
	return appendString(signed, signatureBlob)
}

func defaultSignatureAlgorithm(key crypto.PublicKey) string {
	switch key.(type) {
	case ed25519.PublicKey:
		return KeyTypeEd25519
	case *ecdsa.PublicKey:
		return KeyTypeECDSA
	case *rsa.PublicKey:
		return "rsa-sha2-256"
	default:
		panic("unsupported test CA key")
	}
}

func encodePrincipals(principals string) []byte {
	if principals == "" {
		return nil
	}

	var out []byte
	for _, principal := range strings.Split(principals, ",") {
		out = appendString(out, []byte(principal))
	}
	return out
}

func signTestData(t *testing.T, key crypto.PrivateKey, algorithm string, data []byte, ecdsaDER bool) []byte {
	t.Helper()
	switch k := key.(type) {
	case ed25519.PrivateKey:
		if algorithm != KeyTypeEd25519 {
			t.Fatalf("unexpected Ed25519 signature algorithm %q", algorithm)
		}
		return ed25519.Sign(k, data)
	case *ecdsa.PrivateKey:
		if algorithm != KeyTypeECDSA {
			t.Fatalf("unexpected ECDSA signature algorithm %q", algorithm)
		}
		digest := sha256.Sum256(data)
		if ecdsaDER {
			signature, err := ecdsa.SignASN1(rand.Reader, k, digest[:])
			if err != nil {
				t.Fatalf("sign DER ECDSA certificate: %v", err)
			}
			return signature
		}
		r, s, err := ecdsa.Sign(rand.Reader, k, digest[:])
		if err != nil {
			t.Fatalf("sign ECDSA certificate: %v", err)
		}
		var signature []byte
		signature = appendMPInt(signature, r)
		signature = appendMPInt(signature, s)
		return signature
	case *rsa.PrivateKey:
		var (
			hash   crypto.Hash
			digest []byte
		)
		switch algorithm {
		case "rsa-sha2-256":
			hash = crypto.SHA256
			sum := sha256.Sum256(data)
			digest = sum[:]
		case "rsa-sha2-512":
			hash = crypto.SHA512
			sum := sha512.Sum512(data)
			digest = sum[:]
		case "ssh-rsa":
			hash = crypto.SHA1
			sum := sha1.Sum(data)
			digest = sum[:]
		default:
			t.Fatalf("unexpected RSA signature algorithm %q", algorithm)
		}
		signature, err := rsa.SignPKCS1v15(rand.Reader, k, hash, digest)
		if err != nil {
			t.Fatalf("sign RSA certificate: %v", err)
		}
		return signature
	default:
		t.Fatalf("unsupported test CA private key %T", key)
		return nil
	}
}

func verifyOptionsFor(ca *testCA, typ CertificateType, principal string) VerifyOptions {
	options := VerifyOptions{
		ExpectedType: typ,
		Principal:    principal,
		Now:          testNow(),
		MaxValidity:  2 * time.Hour,
	}
	switch typ {
	case CertificateTypeUser:
		options.UserCAs = []crypto.PublicKey{ca.publicKey}
	case CertificateTypeHost:
		options.HostCAs = []crypto.PublicKey{ca.publicKey}
	}
	return options
}

func appendUnsignedString(dst []byte, value string) []byte {
	out := make([]byte, 4+len(value))
	binary.BigEndian.PutUint32(out[:4], uint32(len(value)))
	copy(out[4:], value)
	return append(dst, out...)
}
