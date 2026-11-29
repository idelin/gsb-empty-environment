package rpki

import (
	"crypto"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"crypto/x509/pkix"
	"math/big"
	"time"
)

type fixture struct {
	caKey  *rsa.PrivateKey
	caCert *x509.Certificate
	eeKey  *rsa.PrivateKey
	eeCert *x509.Certificate
}

var fixtureSerialCounter int64

func newFixture() *fixture {
	caKey, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		panic(err)
	}
	eeKey, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		panic(err)
	}

	now := time.Now().UTC()
	fixtureSerialCounter++
	caTemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(fixtureSerialCounter * 10),
		Subject:               pkix.Name{CommonName: "Test RPKI CA"},
		NotBefore:             now.Add(-time.Hour),
		NotAfter:              now.Add(24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
	}
	caDER, err := x509.CreateCertificate(rand.Reader, caTemplate, caTemplate, &caKey.PublicKey, caKey)
	if err != nil {
		panic(err)
	}
	caCert, err := x509.ParseCertificate(caDER)
	if err != nil {
		panic(err)
	}

	eeTemplate := &x509.Certificate{
		SerialNumber: big.NewInt(fixtureSerialCounter*10 + 1),
		Subject:      pkix.Name{CommonName: "Test RPKI Manifest EE"},
		NotBefore:    now.Add(-time.Hour),
		NotAfter:     now.Add(12 * time.Hour),
		KeyUsage:     x509.KeyUsageDigitalSignature,
		ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth, x509.ExtKeyUsageClientAuth},
	}
	eeDER, err := x509.CreateCertificate(rand.Reader, eeTemplate, caCert, &eeKey.PublicKey, caKey)
	if err != nil {
		panic(err)
	}
	eeCert, err := x509.ParseCertificate(eeDER)
	if err != nil {
		panic(err)
	}

	return &fixture{caKey: caKey, caCert: caCert, eeKey: eeKey, eeCert: eeCert}
}

// cmsBuildOptions lets individual tests corrupt one structural element
// while keeping every other byte a valid, parseable DER encoding.
type cmsBuildOptions struct {
	eContent          []byte
	contentTypeOID    []byte
	signingTime       time.Time
	unsortedAttrs     bool
	wrongDigest       bool
	wrongContentType  bool
	omitSigningTime   bool
	includeExtraAttr  bool
	includeUnsigned   bool
	nonMinimalInteger bool
	indefiniteLength  bool
	nonCanonicalLen   bool
	signerKey         *rsa.PrivateKey // defaults to fixture EE key
	digestAlgParams   []byte          // nil = absent; otherwise parameter TLV
	sigAlgParams      []byte
	wrongVersion      *int64
	certOverride      *x509.Certificate
	sidCert           *x509.Certificate // defaults to fixture EE cert
	wrongSDVersion    *int64
}

// buildCMS constructs a DER id-signedData ContentInfo around eContent.
func (f *fixture) buildCMS(opts cmsBuildOptions) []byte {
	if opts.contentTypeOID == nil {
		opts.contentTypeOID = oidContentTypeManifest
	}
	if opts.signingTime.IsZero() {
		opts.signingTime = time.Now().UTC()
	}

	eContent := opts.eContent
	digest := sha256.Sum256(eContent)
	if opts.wrongDigest {
		digest[0] ^= 0xff
	}

	// SignedAttributes (sorted SET inside the implicit [0] wrapper).
	contentTypeAttr := derSequence(
		derOID(oidAttrContentType),
		derSet(derOID(derConcat(opts.contentTypeOID))),
	)
	if opts.wrongContentType {
		contentTypeAttr = derSequence(
			derOID(oidAttrContentType),
			derSet(derOID(oidData)),
		)
	}
	digestAttr := derSequence(
		derOID(oidAttrMessageDigest),
		derSet(derOctetString(digest[:])),
	)
	signingTimeAttr := derSequence(
		derOID(oidAttrSigningTime),
		derSet(derUTCTime(opts.signingTime.Format("060102150405Z"))),
	)

	var attrMembers [][]byte
	attrMembers = append(attrMembers, contentTypeAttr, digestAttr)
	if !opts.omitSigningTime {
		attrMembers = append(attrMembers, signingTimeAttr)
	}
	if opts.includeExtraAttr {
		extra := derSequence(
			derOID(oidRSAEncryption),
			derSet(derBoolean(true)),
		)
		attrMembers = append(attrMembers, extra)
	}

	var signedAttrsContent []byte
	if opts.unsortedAttrs {
		// Reverse DER order on purpose.
		for i := len(attrMembers) - 1; i >= 0; i-- {
			signedAttrsContent = append(signedAttrsContent, attrMembers[i]...)
		}
	} else {
		signedAttrsContent = derSetSorted(attrMembers...)[2:] // strip tag+length
	}

	// Signature input: same bytes with universal SET tag (0x31).
	signatureInput := append([]byte{0x31}, derLength(len(signedAttrsContent))...)
	signatureInput = append(signatureInput, signedAttrsContent...)

	signingKey := f.eeKey
	if opts.signerKey != nil {
		signingKey = opts.signerKey
	}
	hashed := sha256.Sum256(signatureInput)
	signature, err := rsa.SignPKCS1v15(rand.Reader, signingKey, crypto.SHA256, hashed[:])
	if err != nil {
		panic(err)
	}

	digestAlg := derSequence(derOID(oidSHA256))
	if opts.digestAlgParams != nil {
		digestAlg = derSequence(derOID(oidSHA256), derConcat(opts.digestAlgParams))
	}
	sigAlg := derSequence(derOID(oidSHA256WithRSA))
	if opts.sigAlgParams != nil {
		sigAlg = derSequence(derOID(oidSHA256WithRSA), derConcat(opts.sigAlgParams))
	}

	eeDER := f.eeCert.Raw
	if opts.certOverride != nil {
		eeDER = opts.certOverride.Raw
	}

	sidVersion := int64(1)
	if opts.wrongVersion != nil {
		sidVersion = *opts.wrongVersion
	}

	sidCert := f.eeCert
	if opts.sidCert != nil {
		sidCert = opts.sidCert
	}
	sid := derSequence(sidCert.RawIssuer, derInteger(sidCert.SerialNumber))
	signedAttrsImplicit := derContext(0, true, signedAttrsContent)
	signerInfo := derSequence(
		derInt64(sidVersion),
		sid,
		digestAlg,
		signedAttrsImplicit,
		sigAlg,
		derOctetString(signature),
	)
	if opts.includeUnsigned {
		unsignedAttrs := derContext(1, true,
			derSetSorted(derSequence(derOID(oidRSAEncryption), derSet(derBoolean(false))))[2:])
		signerInfo = derSequence(
			derInt64(sidVersion),
			sid,
			digestAlg,
			signedAttrsImplicit,
			sigAlg,
			derOctetString(signature),
			unsignedAttrs,
		)
	}

	sdVersion := derInt64(3)
	if opts.nonMinimalInteger {
		// 0x02 0x02 0x00 0x03 -> non-minimal INTEGER 3.
		sdVersion = []byte{tagInteger, 0x02, 0x00, 0x03}
	}
	if opts.wrongSDVersion != nil {
		sdVersion = derInt64(*opts.wrongSDVersion)
	}

	signedData := derSequence(
		sdVersion,
		derSetSorted(digestAlg),
		derSequence(
			derOID(opts.contentTypeOID),
			derContext(0, true, derOctetString(eContent)),
		),
		derContext(0, true, eeDER),
		derSetSorted(signerInfo),
	)

	contentInfo := derSequence(
		derOID(oidSignedData),
		derContext(0, true, signedData),
	)

	switch {
	case opts.indefiniteLength:
		return withIndefiniteLength(contentInfo)
	case opts.nonCanonicalLen:
		return withNonCanonicalLength(contentInfo)
	default:
		return contentInfo
	}
}
