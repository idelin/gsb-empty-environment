package rpki

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"encoding/asn1"
	"errors"
	"math/big"
	"time"
)

// Sentinel errors for CMS SignedData validation failures.
var (
	ErrNonDER                = errors.New("rpki: object is not canonical DER")
	ErrNotSignedData         = errors.New("rpki: outer ContentInfo is not id-signedData")
	ErrBadDigestAlgorithm    = errors.New("rpki: digest algorithm must be SHA-256")
	ErrBadSignatureAlgorithm = errors.New("rpki: signature algorithm must be SHA-256 with RSA or ECDSA")
	ErrSignerCount           = errors.New("rpki: SignedData must contain exactly one SignerInfo")
	ErrCertificateCount      = errors.New("rpki: SignedData must contain exactly one embedded certificate")
	ErrCRLsPresent           = errors.New("rpki: RPKI SignedData must not carry CRLs")
	ErrMissingSignedAttrs    = errors.New("rpki: SignerInfo must carry signedAttrs")
	ErrUnsignedAttrsPresent  = errors.New("rpki: unsignedAttrs are not permitted")
	ErrBadMessageDigest      = errors.New("rpki: signedAttrs messageDigest does not match eContent")
	ErrBadContentType        = errors.New("rpki: signedAttrs contentType does not match encapContentInfo")
	ErrMissingSignedAttr     = errors.New("rpki: mandatory signed attribute is missing")
	ErrAttrOrder             = errors.New("rpki: signedAttrs are not sorted in DER order")
	ErrBadSignature          = errors.New("rpki: signature over signedAttrs failed verification")
	ErrEEIsCA                = errors.New("rpki: end-entity certificate must have cA=FALSE")
	ErrEEMissingIPBlocks     = errors.New("rpki: end-entity certificate must carry RFC 3779 ipAddrBlocks")
	ErrUntrustedCA           = errors.New("rpki: end-entity certificate is not signed by the trusted parent CA")
	ErrEERevoked             = errors.New("rpki: end-entity certificate is revoked")
	ErrSIDMismatch           = errors.New("rpki: SignerIdentifier does not identify the embedded EE certificate")
	ErrNoEContent            = errors.New("rpki: encapContentInfo eContent is absent")
	ErrEEExpired             = errors.New("rpki: end-entity certificate is outside its validity window")
	ErrSigningTime           = errors.New("rpki: signing-time is outside the EE certificate validity window")
)

// algorithmIdentifier mirrors AlgorithmIdentifier with captured parameters.
type algorithmIdentifier struct {
	Algorithm  asn1.ObjectIdentifier
	Parameters asn1.RawValue `asn1:"optional"`
}

type contentInfo struct {
	ContentType asn1.ObjectIdentifier
	Content     asn1.RawValue `asn1:"explicit,tag:0"`
}

type encapContentInfo struct {
	EContentType asn1.ObjectIdentifier
	EContent     asn1.RawValue `asn1:"optional,tag:0"`
}

type signedData struct {
	Version          int
	DigestAlgorithms []algorithmIdentifier `asn1:"set"`
	EncapContentInfo encapContentInfo
	Certificates     asn1.RawValue `asn1:"optional,implicit,tag:0"`
	CRLs             asn1.RawValue `asn1:"optional,implicit,tag:1"`
	SignerInfos      []signerInfo  `asn1:"set"`
}

type attribute struct {
	Type  asn1.ObjectIdentifier
	Value asn1.RawValue `asn1:"set"`
}

type issuerAndSerialNumber struct {
	Issuer asn1.RawValue
	Serial asn1.RawValue
}

type signerInfo struct {
	Version            int
	SID                issuerAndSerialNumber `asn1:"implicit,tag:0"`
	DigestAlgorithm    algorithmIdentifier
	SignedAttrs        asn1.RawValue `asn1:"optional,implicit,tag:0"`
	SignatureAlgorithm algorithmIdentifier
	Signature          asn1.BitString
	UnsignedAttrs      asn1.RawValue `asn1:"optional,implicit,tag:1"`
}

// SignedObject is the validated result of parsing a CMS SignedData object.
type SignedObject struct {
	ContentType asn1.ObjectIdentifier
	EE          *x509.Certificate
	IPBlocks    map[uint16]*IPSet
	// EContent is the raw OCTET STRING payload (eContent bytes).
	EContent []byte
}

// Validator holds the clock and CRL set used when verifying signed objects.
// The zero value is not usable; use NewValidator.
type Validator struct {
	now  func() time.Time
	crls map[string]*x509.RevocationList
}

// NewValidator creates a Validator. CRLs may be registered later with
// AddCRL; when no CRL is registered for an EE issuer, revocation is not
// enforced for that issuer.
func NewValidator() *Validator {
	return &Validator{
		now:  time.Now,
		crls: make(map[string]*x509.RevocationList),
	}
}

// SetClock overrides the time source used for validity window checks.
func (v *Validator) SetClock(clock func() time.Time) {
	if clock != nil {
		v.now = clock
	}
}

// AddCRL registers a CRL used to check revocation of certificates issued by
// the CRL issuer.
func (v *Validator) AddCRL(crl *x509.RevocationList) {
	if crl == nil {
		return
	}
	v.crls[string(crl.RawIssuer)] = crl
}

// VerifySignedObject performs full RFC 6488 outer-shell validation of data
// against the supplied parent CA certificate.
func (v *Validator) VerifySignedObject(data []byte, parentCA *x509.Certificate) (*SignedObject, error) {
	if parentCA == nil {
		return nil, errors.New("rpki: parent CA certificate is required")
	}
	if err := strictDERWalk(data); err != nil {
		return nil, err
	}

	var outer contentInfo
	if rest, err := asn1.Unmarshal(data, &outer); err != nil {
		return nil, err
	} else if len(rest) != 0 {
		return nil, ErrNonDER
	}
	if !outer.ContentType.Equal(oidSignedData) {
		return nil, ErrNotSignedData
	}

	var sd signedData
	if rest, err := asn1.Unmarshal(outer.Content.Bytes, &sd); err != nil {
		return nil, err
	} else if len(rest) != 0 {
		return nil, ErrNonDER
	}
	if sd.Version != 3 {
		return nil, errors.New("rpki: SignedData version must be 3")
	}
	if len(sd.DigestAlgorithms) != 1 || !isSHA256(sd.DigestAlgorithms[0]) {
		return nil, ErrBadDigestAlgorithm
	}
	if len(sd.SignerInfos) != 1 {
		return nil, ErrSignerCount
	}
	if sd.CRLs.FullBytes != nil {
		return nil, ErrCRLsPresent
	}

	ee, err := v.extractEE(&sd)
	if err != nil {
		return nil, err
	}

	if err := v.checkSignerInfo(&sd.SignerInfos[0], ee, &sd); err != nil {
		return nil, err
	}
	if err := v.verifyEE(ee, parentCA); err != nil {
		return nil, err
	}

	ipBlocks, err := IPBlocksFromCertificate(ee)
	if err != nil {
		return nil, err
	}

	return &SignedObject{
		ContentType: sd.EncapContentInfo.EContentType,
		EE:          ee,
		IPBlocks:    ipBlocks,
		EContent:    extractEContent(sd),
	}, nil
}

func extractEContent(sd signedData) []byte {
	raw := sd.EncapContentInfo.EContent
	if raw.FullBytes == nil {
		return nil
	}
	var content []byte
	if _, err := asn1.Unmarshal(raw.FullBytes, &content); err != nil {
		return raw.Bytes
	}
	return content
}

func (v *Validator) extractEE(sd *signedData) (*x509.Certificate, error) {
	if sd.Certificates.FullBytes == nil || len(sd.Certificates.Bytes) == 0 {
		return nil, ErrCertificateCount
	}
	if sd.Certificates.Tag != 0 || sd.Certificates.Class != 2 || !sd.Certificates.IsCompound {
		return nil, errors.New("rpki: unexpected certificate choice in SignedData")
	}
	var certs [][]byte
	if rest, err := asn1.Unmarshal(sd.Certificates.Bytes, &certs); err != nil || len(rest) != 0 {
		return nil, ErrCertificateCount
	}
	if len(certs) != 1 {
		return nil, ErrCertificateCount
	}
	return x509.ParseCertificate(certs[0])
}

func (v *Validator) checkSignerInfo(si *signerInfo, ee *x509.Certificate, sd *signedData) error {
	if si.Version != 1 {
		return errors.New("rpki: SignerInfo version must be 1")
	}
	if !isSHA256(si.DigestAlgorithm) {
		return ErrBadDigestAlgorithm
	}
	if !isRSAorECDSASHA256(si.SignatureAlgorithm, ee) {
		return ErrBadSignatureAlgorithm
	}
	if si.UnsignedAttrs.FullBytes != nil {
		return ErrUnsignedAttrsPresent
	}
	if si.SignedAttrs.FullBytes == nil {
		return ErrMissingSignedAttrs
	}
	if sd.EncapContentInfo.EContent.FullBytes == nil {
		return ErrNoEContent
	}
	if err := checkSID(&si.SID, ee); err != nil {
		return err
	}

	var attrs []attribute
	if rest, err := asn1.Unmarshal(si.SignedAttrs.Bytes, &attrs); err != nil {
		return err
	} else if len(rest) != 0 {
		return ErrNonDER
	}
	if err := v.checkSignedAttrs(attrs, sd, ee); err != nil {
		return err
	}

	// RFC 5652 §5.4: verify over the DER encoding of the SET OF value,
	// obtained by replacing the implicit [0] tag with the universal SET tag.
	signatureInput := append([]byte(nil), si.SignedAttrs.FullBytes...)
	signatureInput[0] = 0x31

	hash := sha256.Sum256(signatureInput)
	switch pub := ee.PublicKey.(type) {
	case *rsa.PublicKey:
		if err := rsa.VerifyPKCS1v15(pub, crypto.SHA256, hash[:], si.Signature.Bytes); err != nil {
			return ErrBadSignature
		}
	case *ecdsa.PublicKey:
		var esig struct{ R, S *big.Int }
		if _, err := asn1.Unmarshal(si.Signature.Bytes, &esig); err != nil {
			return ErrBadSignature
		}
		if !ecdsa.Verify(pub, hash[:], esig.R, esig.S) {
			return ErrBadSignature
		}
	default:
		return errors.New("rpki: EE certificate uses an unsupported public key type")
	}
	return nil
}

func checkSID(sid *issuerAndSerialNumber, ee *x509.Certificate) error {
	var issuer asn1.RawValue
	if rest, err := asn1.Unmarshal(ee.RawIssuer, &issuer); err != nil || len(rest) != 0 {
		return ErrSIDMismatch
	}
	if !sameRawValue(sid.Issuer, issuer) {
		return ErrSIDMismatch
	}
	serialDER, err := asn1.Marshal(ee.SerialNumber)
	if err != nil {
		return ErrSIDMismatch
	}
	var serial asn1.RawValue
	if _, err := asn1.Unmarshal(serialDER, &serial); err != nil {
		return ErrSIDMismatch
	}
	if !sameRawValue(sid.Serial, serial) {
		return ErrSIDMismatch
	}
	return nil
}

func sameRawValue(a, b asn1.RawValue) bool {
	da, _ := asn1.Marshal(a)
	db, _ := asn1.Marshal(b)
	return string(da) == string(db)
}

func (v *Validator) checkSignedAttrs(attrs []attribute, sd *signedData, ee *x509.Certificate) error {
	for i := 1; i < len(attrs); i++ {
		if compareOID(attrs[i-1].Type, attrs[i].Type) >= 0 {
			return ErrAttrOrder
		}
	}
	var sawContentType, sawDigest, sawSigningTime bool
	for _, attr := range attrs {
		// attr.Value is the SET OF ANY: its Bytes hold the encoded members
		// directly (no SET tag/length wrapper).
		var values []asn1.RawValue
		remaining := attr.Value.Bytes
		for len(remaining) > 0 {
			var element asn1.RawValue
			var err error
			remaining, err = asn1.Unmarshal(remaining, &element)
			if err != nil {
				return errors.New("rpki: malformed signed attribute value")
			}
			values = append(values, element)
		}
		if len(attr.Value.Bytes) == 0 || len(values) != 1 {
			return errors.New("rpki: signed attribute must contain exactly one value")
		}
		switch {
		case attr.Type.Equal(oidContentType):
			var ct asn1.ObjectIdentifier
			if _, err := asn1.Unmarshal(values[0].FullBytes, &ct); err != nil || !ct.Equal(sd.EncapContentInfo.EContentType) {
				return ErrBadContentType
			}
			sawContentType = true
		case attr.Type.Equal(oidMessageDigest):
			var digest []byte
			if _, err := asn1.Unmarshal(values[0].FullBytes, &digest); err != nil {
				return ErrBadMessageDigest
			}
			want := sha256.Sum256(extractEContent(*sd))
			if len(digest) != sha256.Size || string(digest) != string(want[:]) {
				return ErrBadMessageDigest
			}
			sawDigest = true
		case attr.Type.Equal(oidSigningTime):
			var signingTime time.Time
			if _, err := asn1.Unmarshal(values[0].FullBytes, &signingTime); err != nil {
				return errors.New("rpki: malformed signing-time attribute")
			}
			if signingTime.Before(ee.NotBefore) || signingTime.After(ee.NotAfter) {
				return ErrSigningTime
			}
			sawSigningTime = true
		}
	}
	if !sawContentType || !sawDigest || !sawSigningTime {
		return ErrMissingSignedAttr
	}
	return nil
}

func (v *Validator) verifyEE(ee, parentCA *x509.Certificate) error {
	now := v.now()
	if now.Before(ee.NotBefore) || now.After(ee.NotAfter) {
		return ErrEEExpired
	}

	var basic struct {
		IsCA bool `asn1:"optional"`
	}
	var hasBasic bool
	for _, ext := range ee.Extensions {
		if ext.Id.Equal(oidExtBasicConstraints) {
			hasBasic = true
			if rest, err := asn1.Unmarshal(ext.Value, &basic); err != nil || len(rest) != 0 {
				return errors.New("rpki: malformed basic constraints extension")
			}
		}
	}
	if !hasBasic || basic.IsCA {
		return ErrEEIsCA
	}

	hasIPBlocks := false
	for _, ext := range ee.Extensions {
		if ext.Id.Equal(oidExtPEIPAddrBlocks) {
			hasIPBlocks = true
			break
		}
	}
	if !hasIPBlocks {
		return ErrEEMissingIPBlocks
	}

	if err := ee.CheckSignatureFrom(parentCA); err != nil {
		return ErrUntrustedCA
	}

	if crl, ok := v.crls[string(ee.RawIssuer)]; ok {
		if err := v.checkCRL(crl, ee, parentCA); err != nil {
			return err
		}
	}
	return nil
}

func (v *Validator) checkCRL(crl *x509.RevocationList, ee, parentCA *x509.Certificate) error {
	now := v.now()
	if now.Before(crl.ThisUpdate) || (!crl.NextUpdate.IsZero() && now.After(crl.NextUpdate)) {
		return errors.New("rpki: CRL is outside its validity window")
	}
	if err := crl.CheckSignatureFrom(parentCA); err != nil {
		return errors.New("rpki: CRL signature does not verify against parent CA")
	}
	for _, revoked := range crl.RevokedCertificates {
		if revoked.SerialNumber.Cmp(ee.SerialNumber) == 0 {
			return ErrEERevoked
		}
	}
	return nil
}

func isSHA256(alg algorithmIdentifier) bool {
	if !alg.Algorithm.Equal(oidSHA256) {
		return false
	}
	return alg.Parameters.FullBytes == nil || isNullParams(alg.Parameters)
}

func isNullParams(raw asn1.RawValue) bool {
	return raw.Tag == tagNull && raw.Class == 0 && !raw.IsCompound && len(raw.Bytes) == 0
}

func isRSAorECDSASHA256(alg algorithmIdentifier, ee *x509.Certificate) bool {
	switch ee.PublicKey.(type) {
	case *rsa.PublicKey:
		if !alg.Algorithm.Equal(oidSHA256WithRSA) {
			return false
		}
		return alg.Parameters.FullBytes == nil || isNullParams(alg.Parameters)
	case *ecdsa.PublicKey:
		return alg.Algorithm.Equal(oidECDSAWithSHA256) && alg.Parameters.FullBytes == nil
	default:
		return false
	}
}

// compareOID returns -1/0/1 ordering for two OIDs, matching DER's
// lexicographic ordering of the encoded attribute sequences.
func compareOID(a, b asn1.ObjectIdentifier) int {
	limit := len(a)
	if len(b) < limit {
		limit = len(b)
	}
	for i := 0; i < limit; i++ {
		switch {
		case a[i] < b[i]:
			return -1
		case a[i] > b[i]:
			return 1
		}
	}
	switch {
	case len(a) < len(b):
		return -1
	case len(a) > len(b):
		return 1
	default:
		return 0
	}
}
