package brski_test

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"math/big"
	"testing"
	"time"

	"formal.local/w04-940909e00a/brski"
)

// fixedNow is the deterministic verification clock used by every test.
var fixedNow = time.Date(2026, time.December, 4, 12, 0, 0, 0, time.UTC)

// idevSerial is the X.509 serial of the fixture IDevID and the voucher
// serial-number string used by the happy-path vouchers.
const idevSerial = "6006006"

// oidAKI is the Authority Key Identifier extension OID.
var oidAKI = asn1.ObjectIdentifier{2, 5, 29, 35}

// kit bundles a complete PKI topology:
//
//	MASA anchor (signs the outer voucher signature via callback)
//	domain root -> domain intermediate -> Registrar TLS leaf (pinned anchor = root)
//	evil root -> evil Registrar leaf (fake Registrar / wrong pinned anchor)
//	factory CA -> Pledge IDevID (its AKI is the voucher idevid-issuer)
type kit struct {
	t *testing.T

	masaKey  *ecdsa.PrivateKey
	masaCert *x509.Certificate

	domainRootKey  *ecdsa.PrivateKey
	domainRootCert *x509.Certificate

	domainIntKey  *ecdsa.PrivateKey
	domainIntCert *x509.Certificate

	registrarKey  *ecdsa.PrivateKey
	registrarCert *x509.Certificate

	evilRootKey  *ecdsa.PrivateKey
	evilRootCert *x509.Certificate

	evilRegistrarKey  *ecdsa.PrivateKey
	evilRegistrarCert *x509.Certificate

	factoryKey  *ecdsa.PrivateKey
	factoryCert *x509.Certificate

	idevidKey  *ecdsa.PrivateKey
	idevidCert *x509.Certificate
}

func newKit(t *testing.T) *kit {
	t.Helper()
	k := &kit{t: t}

	k.masaKey = mustECDSAKey(t)
	masaTemplate := caTemplate("Test MASA Trust Anchor", 1001)
	k.masaCert = createCertificate(t, masaTemplate, masaTemplate, &k.masaKey.PublicKey, k.masaKey)

	k.domainRootKey = mustECDSAKey(t)
	domainRootTemplate := caTemplate("Example Domain Root CA", 2002)
	k.domainRootCert = createCertificate(t, domainRootTemplate, domainRootTemplate, &k.domainRootKey.PublicKey, k.domainRootKey)

	k.domainIntKey = mustECDSAKey(t)
	domainIntTemplate := caTemplate("Example Domain Intermediate CA", 2003)
	k.domainIntCert = createCertificate(t, domainIntTemplate, k.domainRootCert, &k.domainIntKey.PublicKey, k.domainRootKey)

	k.registrarKey = mustECDSAKey(t)
	registrarTemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(5005),
		Subject:               pkix.Name{CommonName: "registrar.example.net", Organization: []string{"Example Domain"}},
		NotBefore:             fixedNow.Add(-time.Hour),
		NotAfter:              fixedNow.Add(90 * 24 * time.Hour),
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		DNSNames:              []string{"registrar.example.net"},
	}
	k.registrarCert = createCertificate(t, registrarTemplate, k.domainIntCert, &k.registrarKey.PublicKey, k.domainIntKey)

	k.evilRootKey = mustECDSAKey(t)
	evilRootTemplate := caTemplate("Evil Hijacker Domain Root", 3003)
	k.evilRootCert = createCertificate(t, evilRootTemplate, evilRootTemplate, &k.evilRootKey.PublicKey, k.evilRootKey)

	k.evilRegistrarKey = mustECDSAKey(t)
	evilRegistrarTemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(5006),
		Subject:               pkix.Name{CommonName: "registrar.evil.example", Organization: []string{"Evil Corp"}},
		NotBefore:             fixedNow.Add(-time.Hour),
		NotAfter:              fixedNow.Add(90 * 24 * time.Hour),
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		DNSNames:              []string{"registrar.evil.example"},
	}
	k.evilRegistrarCert = createCertificate(t, evilRegistrarTemplate, k.evilRootCert, &k.evilRegistrarKey.PublicKey, k.evilRootKey)

	k.factoryKey = mustECDSAKey(t)
	factoryTemplate := caTemplate("Factory IDevID Issuer CA", 4004)
	k.factoryCert = createCertificate(t, factoryTemplate, factoryTemplate, &k.factoryKey.PublicKey, k.factoryKey)

	k.idevidKey = mustECDSAKey(t)
	idevidSerialNumber, _ := new(big.Int).SetString(idevSerial, 10)
	idevidTemplate := &x509.Certificate{
		SerialNumber:          idevidSerialNumber,
		Subject:               pkix.Name{CommonName: "pledge-" + idevSerial, Organization: []string{"Acme Devices"}},
		NotBefore:             fixedNow.Add(-time.Hour),
		NotAfter:              fixedNow.Add(365 * 24 * time.Hour),
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageDigitalSignature,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth},
		AuthorityKeyId:        k.factoryCert.SubjectKeyId,
	}
	k.idevidCert = createCertificate(t, idevidTemplate, k.factoryCert, &k.idevidKey.PublicKey, k.factoryKey)

	if len(k.idevidCert.AuthorityKeyId) == 0 {
		t.Fatal("fixture IDevID has no Authority Key Identifier")
	}
	return k
}

func mustECDSAKey(t *testing.T) *ecdsa.PrivateKey {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate ECDSA key: %v", err)
	}
	return key
}

func caTemplate(commonName string, serial int64) *x509.Certificate {
	skiSum := sha1.Sum([]byte(fmt.Sprintf("brski-test-subject-key-id-%d", serial)))
	return &x509.Certificate{
		SerialNumber:          big.NewInt(serial),
		Subject:               pkix.Name{CommonName: commonName, Organization: []string{"brski-test"}},
		NotBefore:             fixedNow.Add(-2 * time.Hour),
		NotAfter:              fixedNow.Add(365 * 24 * time.Hour),
		BasicConstraintsValid: true,
		IsCA:                  true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
		SubjectKeyId:          skiSum[:],
	}
}

func createCertificate(t *testing.T, template, parent *x509.Certificate, publicKey any, signer *ecdsa.PrivateKey) *x509.Certificate {
	t.Helper()
	der, err := x509.CreateCertificate(rand.Reader, template, parent, publicKey, signer)
	if err != nil {
		t.Fatalf("x509.CreateCertificate: %v", err)
	}
	certificate, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatalf("x509.ParseCertificate: %v", err)
	}
	return certificate
}

func randomBytes(t *testing.T, length int) []byte {
	t.Helper()
	buf := make([]byte, length)
	if _, err := rand.Read(buf); err != nil {
		t.Fatalf("random bytes: %v", err)
	}
	return buf
}

func b64(data []byte) string {
	return base64.StdEncoding.EncodeToString(data)
}

// akiExtensionValue returns the raw AKI extension extnValue (the DER
// AuthorityKeyIdentifier SEQUENCE) of the given certificate.
func akiExtensionValue(certificate *x509.Certificate) []byte {
	for _, extension := range certificate.Extensions {
		if extension.Id.Equal(oidAKI) {
			return extension.Value
		}
	}
	return nil
}

// voucherOptions controls construction of a voucher JSON document.
type voucherOptions struct {
	Assertion           brski.Assertion
	Serial              string
	IncludeIDEVIDIssuer bool
	IDEVIDIssuerBinary  []byte
	PinnedDER           []byte
	IncludeNonce        bool
	Nonce               []byte
	HasCreated          bool
	Created             time.Time
	HasExpires          bool
	Expires             time.Time
	RevocationChecks    string
	ExtraFields         map[string]any
}

// voucherJSON marshals a voucher document according to the options.
func (k *kit) voucherJSON(options voucherOptions) []byte {
	k.t.Helper()
	voucher := map[string]any{}
	if options.Assertion != "" {
		voucher["assertion"] = string(options.Assertion)
	}
	if options.Serial != "" {
		voucher["serial-number"] = options.Serial
	}
	if options.IncludeIDEVIDIssuer {
		voucher["idevid-issuer"] = b64(options.IDEVIDIssuerBinary)
	}
	pinnedDER := options.PinnedDER
	if pinnedDER == nil {
		pinnedDER = k.domainRootCert.Raw
	}
	voucher["pinned-domain-cert"] = b64(pinnedDER)
	if options.RevocationChecks != "" {
		voucher["domain-cert-revocation-checks"] = options.RevocationChecks
	}
	if options.IncludeNonce {
		voucher["nonce"] = b64(options.Nonce)
	}
	if options.HasCreated {
		voucher["created-on"] = options.Created.Format(time.RFC3339)
	}
	if options.HasExpires {
		voucher["expires-on"] = options.Expires.Format(time.RFC3339)
	}
	for key, value := range options.ExtraFields {
		voucher[key] = value
	}
	document := map[string]any{brski.VoucherWrapperKey: voucher}
	encoded, err := json.Marshal(document)
	if err != nil {
		k.t.Fatalf("marshal voucher JSON: %v", err)
	}
	return encoded
}

// validRealtimeVoucher builds a fully valid real-time voucher for the
// fixture IDevID, pinned to the legitimate domain root.
func (k *kit) validRealtimeVoucher(nonce []byte) []byte {
	return k.voucherJSON(voucherOptions{
		Assertion:           brski.AssertionVerified,
		Serial:              idevSerial,
		IncludeIDEVIDIssuer: true,
		IDEVIDIssuerBinary:  k.idevidCert.AuthorityKeyId,
		PinnedDER:           k.domainRootCert.Raw,
		IncludeNonce:        true,
		Nonce:               nonce,
		HasCreated:          true,
		Created:             fixedNow.Add(-time.Hour),
		HasExpires:          true,
		Expires:             fixedNow.Add(time.Hour),
		RevocationChecks:    string(brski.RevocationChecksEnabled),
	})
}

// signMASA signs content with the fixture MASA key using ECDSA-SHA256
// (ASN.1 signature), standing in for the outer envelope signature.
func (k *kit) signMASA(content []byte) []byte {
	return signWithKey(k.t, k.masaKey, content)
}

func signWithKey(t *testing.T, key *ecdsa.PrivateKey, content []byte) []byte {
	t.Helper()
	digest := sha256.Sum256(content)
	signature, err := ecdsa.SignASN1(rand.Reader, key, digest[:])
	if err != nil {
		t.Fatalf("sign content: %v", err)
	}
	return signature
}

// masaCallback returns the host SignatureFunc that verifies outer signatures
// against the pre-provisioned MASA trust anchor (the fixture MASA key/cert).
func (k *kit) masaCallback() brski.SignatureFunc {
	publicKey := &k.masaKey.PublicKey
	return func(content, signature []byte) error {
		digest := sha256.Sum256(content)
		if !ecdsa.VerifyASN1(publicKey, digest[:], signature) {
			return errors.New("outer signature does not verify against the trusted MASA anchor")
		}
		return nil
	}
}

// realtimeRequest builds a Request using the legitimate fixture chain and
// the given session nonce.
func (k *kit) realtimeRequest(document, signature, nonce []byte) *brski.Request {
	return &brski.Request{
		VoucherJSON:    document,
		OuterSignature: signature,
		IDevID:         k.idevidCert,
		RegistrarChain: []*x509.Certificate{k.registrarCert, k.domainIntCert},
		ExpectedNonce:  nonce,
	}
}

// clockPolicy returns DefaultPolicy with the deterministic test clock.
func clockPolicy() brski.Policy {
	policy := brski.DefaultPolicy()
	policy.Now = func() time.Time { return fixedNow }
	return policy
}

// requireErrorIs fails the test if err does not wrap want.
func requireErrorIs(t *testing.T, err error, want error) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error wrapping %v, got nil", want)
	}
	if !errors.Is(err, want) {
		t.Fatalf("expected error wrapping %v, got %v", want, err)
	}
}

func requireNoError(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
}

// baseVoucherInner returns the field list (without enclosing braces) of a
// complete valid voucher document for raw-JSON parser negative tests.
func (k *kit) baseVoucherInner() string {
	nonceB64 := b64(bytes.Repeat([]byte{0x5a}, 20))
	return fmt.Sprintf(
		`"created-on":%q,"expires-on":%q,"assertion":"verified","serial-number":%q,`+
			`"idevid-issuer":%q,"pinned-domain-cert":%q,"domain-cert-revocation-checks":"enabled","nonce":%q`,
		fixedNow.Add(-time.Hour).Format(time.RFC3339),
		fixedNow.Add(time.Hour).Format(time.RFC3339),
		idevSerial,
		b64(k.idevidCert.AuthorityKeyId),
		b64(k.domainRootCert.Raw),
		nonceB64,
	)
}

func wrapVoucherInner(inner string) []byte {
	return []byte(`{"ietf-voucher:voucher":{` + inner + `}}`)
}
