package crlmerge

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/sha512"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"math/big"
	"time"
)

type testCA struct {
	cert *x509.Certificate
	der  []byte
	key  crypto.Signer
}

type testLeaf struct {
	cert *x509.Certificate
	der  []byte
	key  crypto.Signer
}

func newTestCA(t testingHelper, key crypto.Signer) *testCA {
	t.Helper()
	template := &x509.Certificate{
		SerialNumber:          big.NewInt(1),
		Subject:               pkix.Name{CommonName: "crlmerge test CA", Organization: []string{"crlmerge"}},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
	}
	der, err := x509.CreateCertificate(rand.Reader, template, template, key.Public(), key)
	if err != nil {
		t.Fatalf("create CA certificate: %v", err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatalf("parse CA certificate: %v", err)
	}
	return &testCA{cert: cert, der: der, key: key}
}

func newECKey(t testingHelper) *ecdsa.PrivateKey {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate EC key: %v", err)
	}
	return key
}

func newRSAKey(t testingHelper) *rsa.PrivateKey {
	t.Helper()
	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatalf("generate RSA key: %v", err)
	}
	return key
}

func issueLeaf(t testingHelper, ca *testCA, serial int64, isCA bool, crlURLs []string) *testLeaf {
	t.Helper()
	key := newECKey(t)
	usage := x509.KeyUsageDigitalSignature
	template := &x509.Certificate{
		SerialNumber:          big.NewInt(serial),
		Subject:               pkix.Name{CommonName: "leaf"},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(24 * time.Hour),
		KeyUsage:              usage,
		CRLDistributionPoints: crlURLs,
	}
	if isCA {
		template.IsCA = true
		template.BasicConstraintsValid = true
		template.KeyUsage = x509.KeyUsageCertSign | x509.KeyUsageDigitalSignature
	}
	der, err := x509.CreateCertificate(rand.Reader, template, ca.cert, key.Public(), ca.key)
	if err != nil {
		t.Fatalf("issue leaf: %v", err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatalf("parse leaf: %v", err)
	}
	return &testLeaf{cert: cert, der: der, key: key}
}

// testingHelper is the subset of *testing.T used by the helpers.
type testingHelper interface {
	Helper()
	Fatalf(format string, args ...any)
	Fatal(args ...any)
}

// crlEntrySpec describes one revoked certificate for the DER CRL builder.
type crlEntrySpec struct {
	Serial *big.Int
	Time   time.Time
	Reason ReasonCode
}

// testIDP mirrors IDP for builder input.
type testIDP struct {
	FullNameURIs               []string
	OnlyContainsUserCerts      bool
	OnlyContainsCACerts        bool
	OnlyContainsAttributeCerts bool
	IndirectCRL                bool
	OnlySomeReasons            ReasonSet
	includeReasons             bool
}

// crlSpec is the full input to the hand-rolled DER CRL builder.
type crlSpec struct {
	Number       int64
	BaseNumber   int64
	IsDelta      bool
	ThisUpdate   time.Time
	NextUpdate   time.Time
	Entries      []crlEntrySpec
	IDP          *testIDP
	omitCRLNum   bool
	deltaNonCrit bool
	idpNonCrit   bool
	extraCrit    *extension
	version      *int
	omitNext     bool
}

func buildCRL(t testingHelper, ca *testCA, spec crlSpec) []byte {
	t.Helper()

	algo := signatureAI(ca.key)

	var exts []extension
	akiExt := mustExt(t, oidAuthorityKeyIdentifier, false, authorityKeyIdentifierASN1{
		KeyIdentifier: ca.cert.SubjectKeyId,
	})
	exts = append(exts, akiExt)

	if !spec.omitCRLNum {
		exts = append(exts, mustExt(t, oidCRLNumber, false, new(big.Int).SetInt64(spec.Number)))
	}
	if spec.IsDelta {
		exts = append(exts, mustExt(t, oidDeltaCRLIndicator, !spec.deltaNonCrit,
			new(big.Int).SetInt64(spec.BaseNumber)))
	}
	if spec.IDP != nil {
		exts = append(exts, buildIDPExt(t, spec.IDP, !spec.idpNonCrit))
	}
	if spec.extraCrit != nil {
		exts = append(exts, *spec.extraCrit)
	}

	var revoked []revokedCertASN1
	for _, e := range spec.Entries {
		rc := revokedCertASN1{
			SerialNumber:   e.Serial,
			RevocationDate: e.Time.UTC(),
		}
		if e.Reason >= 0 {
			rc.Extensions = []extension{
				mustExt(t, oidCRLReason, false, asn1.Enumerated(e.Reason)),
			}
		}
		revoked = append(revoked, rc)
	}

	version := 1
	if spec.version != nil {
		version = *spec.version
	}
	tbs := tbsCertList{
		Version:             version,
		Signature:           algo,
		Issuer:              asn1.RawValue{FullBytes: ca.cert.RawSubject},
		ThisUpdate:          spec.ThisUpdate.UTC(),
		RevokedCertificates: revoked,
		Extensions:          exts,
	}
	if !spec.omitNext {
		tbs.NextUpdate = spec.NextUpdate.UTC()
	}

	tbsDER, err := asn1.Marshal(tbs)
	if err != nil {
		t.Fatalf("marshal TBSCertList: %v", err)
	}
	tbs.Raw = tbsDER

	sig := signTBS(t, ca.key, tbsDER)
	outer := certificateList{
		TBSCertList:        tbs,
		SignatureAlgorithm: algo,
		SignatureValue:     asn1.BitString{Bytes: sig, BitLength: len(sig) * 8},
	}
	der, err := asn1.Marshal(outer)
	if err != nil {
		t.Fatalf("marshal CertificateList: %v", err)
	}
	return der
}

// buildCRLWithExtensions signs a CRL whose CRL extension list is supplied
// verbatim by the caller (cRLNumber and AKI must already be included).
func buildCRLWithExtensions(t testingHelper, ca *testCA, spec crlSpec, exts []extension) []byte {
	t.Helper()
	algo := signatureAI(ca.key)

	var revoked []revokedCertASN1
	for _, e := range spec.Entries {
		rc := revokedCertASN1{
			SerialNumber:   e.Serial,
			RevocationDate: e.Time.UTC(),
		}
		if e.Reason >= 0 {
			rc.Extensions = []extension{
				mustExt(t, oidCRLReason, false, asn1.Enumerated(e.Reason)),
			}
		}
		revoked = append(revoked, rc)
	}

	tbs := tbsCertList{
		Version:             1,
		Signature:           algo,
		Issuer:              asn1.RawValue{FullBytes: ca.cert.RawSubject},
		ThisUpdate:          spec.ThisUpdate.UTC(),
		NextUpdate:          spec.NextUpdate.UTC(),
		RevokedCertificates: revoked,
		Extensions:          exts,
	}
	tbsDER, err := asn1.Marshal(tbs)
	if err != nil {
		t.Fatalf("marshal TBSCertList: %v", err)
	}
	tbs.Raw = tbsDER

	outer := certificateList{
		TBSCertList:        tbs,
		SignatureAlgorithm: algo,
		SignatureValue: asn1.BitString{
			Bytes:     signTBS(t, ca.key, tbsDER),
			BitLength: 0,
		},
	}
	outer.SignatureValue.BitLength = len(outer.SignatureValue.Bytes) * 8
	der, err := asn1.Marshal(outer)
	if err != nil {
		t.Fatalf("marshal CertificateList: %v", err)
	}
	return der
}

// buildCRLWithSignatureOID builds a CRL signed with an explicit algorithm OID.
// It supports the RSA SHA-2 family OIDs (with matching digest sizes) so the
// SHA-384/SHA-512 verification branches are exercised.
func buildCRLWithSignatureOID(t testingHelper, ca *testCA, spec crlSpec, oid asn1.ObjectIdentifier) []byte {
	t.Helper()
	algo := signatureAI(ca.key)
	algo.Algorithm = oid

	exts := []extension{
		mustExt(t, oidAuthorityKeyIdentifier, false, authorityKeyIdentifierASN1{
			KeyIdentifier: ca.cert.SubjectKeyId,
		}),
		mustExt(t, oidCRLNumber, false, big.NewInt(spec.Number)),
	}
	if spec.IDP != nil {
		exts = append(exts, buildIDPExt(t, spec.IDP, true))
	}

	tbs := tbsCertList{
		Version:    1,
		Signature:  algo,
		Issuer:     asn1.RawValue{FullBytes: ca.cert.RawSubject},
		ThisUpdate: spec.ThisUpdate.UTC(),
		NextUpdate: spec.NextUpdate.UTC(),
		Extensions: exts,
	}
	tbsDER, err := asn1.Marshal(tbs)
	if err != nil {
		t.Fatalf("marshal TBSCertList: %v", err)
	}
	tbs.Raw = tbsDER

	outer := certificateList{
		TBSCertList:        tbs,
		SignatureAlgorithm: algo,
		SignatureValue: asn1.BitString{
			Bytes:     signTBSWithOID(t, ca.key, tbsDER, oid),
			BitLength: 0,
		},
	}
	outer.SignatureValue.BitLength = len(outer.SignatureValue.Bytes) * 8
	der, err := asn1.Marshal(outer)
	if err != nil {
		t.Fatalf("marshal CertificateList: %v", err)
	}
	return der
}

func signTBSWithOID(t testingHelper, key crypto.Signer, tbsDER []byte, oid asn1.ObjectIdentifier) []byte {
	t.Helper()
	var digest []byte
	switch {
	case oid.Equal(oidSHA256WithRSA):
		sum := sha256.Sum256(tbsDER)
		digest = sum[:]
	case oid.Equal(oidSHA384WithRSA):
		sum := sha512.Sum384(tbsDER)
		digest = sum[:]
	default:
		sum := sha512.Sum512(tbsDER)
		digest = sum[:]
	}
	var hashAlg crypto.Hash
	switch {
	case oid.Equal(oidSHA256WithRSA):
		hashAlg = crypto.SHA256
	case oid.Equal(oidSHA384WithRSA):
		hashAlg = crypto.SHA384
	default:
		hashAlg = crypto.SHA512
	}
	sig, err := key.Sign(rand.Reader, digest, hashAlg)
	if err != nil {
		t.Fatalf("sign TBS: %v", err)
	}
	return sig
}

func signatureAI(key crypto.Signer) algorithmIdentifier {
	switch key.(type) {
	case *rsa.PrivateKey:
		return algorithmIdentifier{
			Algorithm: oidSHA256WithRSA,
			Parameters: asn1.RawValue{
				Tag:       asn1.TagNull,
				FullBytes: []byte{0x05, 0x00},
			},
		}
	default:
		return algorithmIdentifier{Algorithm: oidECDSAWithSHA256}
	}
}

func signTBS(t testingHelper, key crypto.Signer, tbsDER []byte) []byte {
	t.Helper()
	sum := sha256.Sum256(tbsDER)
	sig, err := key.Sign(rand.Reader, sum[:], crypto.SHA256)
	if err != nil {
		t.Fatalf("sign TBS: %v", err)
	}
	return sig
}

func mustExt(t testingHelper, oid asn1.ObjectIdentifier, critical bool, value any) extension {
	t.Helper()
	der, err := asn1.Marshal(value)
	if err != nil {
		t.Fatalf("marshal extension %s: %v", oid, err)
	}
	return extension{Id: oid, Critical: critical, Value: der}
}

func buildIDPExt(t testingHelper, in *testIDP, critical bool) extension {
	t.Helper()
	raw := issuingDistributionPointASN1{
		OnlyContainsUserCerts:      in.OnlyContainsUserCerts,
		OnlyContainsCACerts:        in.OnlyContainsCACerts,
		OnlyContainsAttributeCerts: in.OnlyContainsAttributeCerts,
		IndirectCRL:                in.IndirectCRL,
	}
	if len(in.FullNameURIs) > 0 {
		names := make([]asn1.RawValue, 0, len(in.FullNameURIs))
		for _, u := range in.FullNameURIs {
			gn, err := URIGeneralName(u)
			if err != nil {
				t.Fatalf("marshal URI GeneralName: %v", err)
			}
			names = append(names, gn)
		}
		// Wire layout (matches crypto/x509): DistributionPointName fullName is
		// itself a [0] GeneralNames, and IDP/DistributionPoint wraps it in
		// another implicit [0], producing two nested [0] constructed elements.
		var inner []byte
		for _, gn := range names {
			inner = append(inner, gn.FullBytes...)
		}
		fullNameElement := appendImplicitTag(0, inner)
		raw.DistributionPoint = asn1.RawValue{FullBytes: appendImplicitTag(0, fullNameElement)}
	}
	if in.includeReasons {
		raw.OnlySomeReasons = reasonSetToBitString(in.OnlySomeReasons)
	}
	return mustExt(t, oidIssuingDistributionPoint, critical, raw)
}

// implicitContextRaw builds an implicit context-specific [tag] constructed
// element from a universal SEQUENCE DER: the 0x30 header is replaced by
// 0xa0+tag while the SEQUENCE body is preserved. The returned RawValue only
// carries FullBytes, which encoding/asn1 emits verbatim (it never re-tags a
// RawValue that already has FullBytes).
func implicitContextRaw(t testingHelper, tag int, der []byte) asn1.RawValue {
	t.Helper()
	// Replace the universal tag/length header of der with a context-specific
	// constructed [tag] header of the same body length.
	var rv asn1.RawValue
	if rest, err := asn1.Unmarshal(der, &rv); err != nil {
		t.Fatalf("decode element for implicit tagging: %v", err)
	} else if len(rest) != 0 {
		t.Fatal("trailing bytes while implicit tagging")
	}
	head := appendImplicitTag(tag, rv.Bytes)
	return asn1.RawValue{FullBytes: append([]byte(nil), head...)}
}

func appendImplicitTag(tag int, content []byte) []byte {
	out := []byte{0xa0 + byte(tag)}
	n := len(content)
	switch {
	case n < 0x80:
		out = append(out, byte(n))
	case n < 0x100:
		out = append(out, 0x81, byte(n))
	case n < 0x10000:
		out = append(out, 0x82, byte(n>>8), byte(n))
	default:
		out = append(out, 0x83, byte(n>>16), byte(n>>8), byte(n))
	}
	return append(out, content...)
}

func reasonSetToBitString(set ReasonSet) asn1.BitString {
	var bits []byte
	var bitLen int
	for bit := 0; bit < 16; bit++ {
		if set&(1<<uint(bit)) != 0 {
			if bitLen < bit+1 {
				bitLen = bit + 1
			}
		}
	}
	if bitLen == 0 {
		return asn1.BitString{}
	}
	byteLen := (bitLen + 7) / 8
	bits = make([]byte, byteLen)
	for bit := 0; bit < bitLen; bit++ {
		if set&(1<<uint(bit)) != 0 {
			bits[bit/8] |= 1 << uint(7-bit%8)
		}
	}
	unused := byteLen*8 - bitLen
	_ = unused
	return asn1.BitString{Bytes: bits, BitLength: bitLen}
}

// buildCertDPExtension builds a cRLDistributionPoints extension value with a
// single fullName URI and an optional reason partition.
func buildCertDPExtension(t testingHelper, uri string, reasons ReasonSet, hasReasons bool, indirectIssuerURIs []string) pkix.Extension {
	t.Helper()
	gn, err := URIGeneralName(uri)
	if err != nil {
		t.Fatalf("URI GeneralName: %v", err)
	}
	dp := distributionPointASN1{
		DistributionPoint: asn1.RawValue{
			FullBytes: appendImplicitTag(0, appendImplicitTag(0, gn.FullBytes)),
		},
	}
	if hasReasons {
		dp.Reason = reasonSetToBitString(reasons)
	}
	if len(indirectIssuerURIs) > 0 {
		dp.CRLIssuer = make([]asn1.RawValue, 0, len(indirectIssuerURIs))
		for _, u := range indirectIssuerURIs {
			issuerGN, err := URIGeneralName(u)
			if err != nil {
				t.Fatalf("cRLIssuer GeneralName: %v", err)
			}
			dp.CRLIssuer = append(dp.CRLIssuer, issuerGN)
		}
	}
	value, err := asn1.Marshal([]distributionPointASN1{dp})
	if err != nil {
		t.Fatalf("marshal cRLDistributionPoints: %v", err)
	}
	return pkix.Extension{Id: oidCRLDistributionPoints, Value: value}
}

// issueLeafWithDPExt issues a leaf carrying a raw cRLDistributionPoints
// extension so reason partitions and cRLIssuer can be tested.
func issueLeafWithDPExt(t testingHelper, ca *testCA, serial int64, isCA bool, dpExt *pkix.Extension) *testLeaf {
	t.Helper()
	key := newECKey(t)
	template := &x509.Certificate{
		SerialNumber: big.NewInt(serial),
		Subject:      pkix.Name{CommonName: "leaf-dp"},
		NotBefore:    time.Now().Add(-time.Hour),
		NotAfter:     time.Now().Add(24 * time.Hour),
		KeyUsage:     x509.KeyUsageDigitalSignature,
	}
	if isCA {
		template.IsCA = true
		template.BasicConstraintsValid = true
		template.KeyUsage = x509.KeyUsageCertSign | x509.KeyUsageDigitalSignature
	}
	if dpExt != nil {
		template.ExtraExtensions = []pkix.Extension{*dpExt}
	}
	der, err := x509.CreateCertificate(rand.Reader, template, ca.cert, key.Public(), ca.key)
	if err != nil {
		t.Fatalf("issue leaf with DP: %v", err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatalf("parse leaf with DP: %v", err)
	}
	return &testLeaf{cert: cert, der: der, key: key}
}
