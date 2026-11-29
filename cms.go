package rpki

import (
	"crypto"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"errors"
	"fmt"
	"math/big"
	"time"
)

// Sentinel errors returned by SignedData parsing and verification.
var (
	ErrNotSignedData          = errors.New("rpki: content is not id-signedData")
	ErrUnsupportedVersion     = errors.New("rpki: unsupported CMS structure version")
	ErrUnsupportedAlgorithm   = errors.New("rpki: unsupported or malformed CMS algorithm identifier")
	ErrMessageDigestMismatch  = errors.New("rpki: signedAttributes messageDigest does not match eContent")
	ErrSignature              = errors.New("rpki: CMS signature verification failed")
	ErrCertificateExpired     = errors.New("rpki: embedded EE certificate is not valid at the current time")
	ErrCertificateNotFound    = errors.New("rpki: no embedded certificate matches SignerInfo SID")
	ErrContentTypeMismatch    = errors.New("rpki: signed content type mismatch")
	ErrRequiredAttribute      = errors.New("rpki: missing or malformed required SignedAttribute")
	ErrUnexpectedSignedAttr   = errors.New("rpki: unexpected SignedAttribute (RFC 6488 allows only three)")
	ErrUnexpectedUnsignedAttr = errors.New("rpki: unsignedAttributes are forbidden in RPKI SignedData")
)

// SignedObject is a parsed CMS SignedData object.
type SignedObject struct {
	// EContent is the raw encapsulated content (e.g. a DER Manifest).
	EContent []byte
	// ContentTypeOID is the DER-encoded eContentType object identifier.
	ContentTypeOID []byte
	// EECert is the end-entity certificate referenced by SignerInfo.
	EECert *x509.Certificate
	// AKI is the keyIdentifier of the EE certificate's AKI extension,
	// decoded with the strict DER decoder.
	AKI []byte
	// SigningTime is the id-signingTime SignedAttribute value.
	SigningTime time.Time

	messageDigest     []byte
	signedAttrsSetDER []byte // full SET encoding used as signature input
	signature         []byte
}

// VerifyOptions controls cryptographic verification of a SignedObject.
type VerifyOptions struct {
	// Now is the reference time for certificate validity; zero means UTC now.
	Now time.Time
	// ClockSkew widens the EE certificate validity window on both sides.
	ClockSkew time.Duration
	// Parent, when set, must be the issuing CA certificate.
	Parent *x509.Certificate
}

// ParseSignedObject strictly decodes a DER CMS ContentInfo carrying
// id-signedData and enforces the RPKI/RFC 6488 structural profile. The
// encapsulated content type must be id-rpkiManifest
// (1.2.840.113549.1.9.16.1.26); use ParseSignedObjectWithContentType to
// accept another eContentType.
func ParseSignedObject(raw []byte) (*SignedObject, error) {
	return ParseSignedObjectWithContentType(raw, oidContentTypeManifest)
}

// ParseSignedObjectWithContentType is ParseSignedObject with an explicit
// expected eContentType (raw DER OID value).
func ParseSignedObjectWithContentType(raw, wantContentType []byte) (*SignedObject, error) {
	outer, err := parseTLV(raw)
	if err != nil {
		return nil, err
	}
	if err := expectUniversal(outer, tagSequence, true); err != nil {
		return nil, err
	}
	ci, err := parseChildren(outer.value)
	if err != nil {
		return nil, err
	}
	if len(ci) != 2 {
		return nil, fmt.Errorf("%w: ContentInfo must have exactly 2 elements, got %d", ErrNotSignedData, len(ci))
	}
	if !oidEquals(ci[0], oidSignedData) {
		return nil, ErrNotSignedData
	}
	if err := expectContext(ci[1], 0, true); err != nil {
		return nil, err
	}
	explicit, err := parseChildren(ci[1].value)
	if err != nil {
		return nil, err
	}
	if len(explicit) != 1 {
		return nil, fmt.Errorf("%w: explicit [0] wrapper must contain one SignedData", ErrNotSignedData)
	}
	sdNode := explicit[0]
	if err := expectUniversal(sdNode, tagSequence, true); err != nil {
		return nil, err
	}

	obj := &SignedObject{}
	if err := parseSignedData(sdNode, wantContentType, obj); err != nil {
		return nil, err
	}
	return obj, nil
}

func parseSignedData(sdNode *tlv, wantContentType []byte, obj *SignedObject) error {
	children, err := parseChildren(sdNode.value)
	if err != nil {
		return err
	}
	if len(children) != 5 && len(children) != 6 {
		return fmt.Errorf("%w: SignedData must contain 5 or 6 elements", ErrUnsupportedVersion)
	}

	// version: RFC 6488 requires CMS SignedData version 3.
	if err := expectUniversal(children[0], tagInteger, false); err != nil {
		return err
	}
	version, err := parseDERInteger(children[0].value)
	if err != nil {
		return err
	}
	if version.Cmp(big.NewInt(3)) != 0 {
		return fmt.Errorf("%w: SignedData version=%s, want 3", ErrUnsupportedVersion, version)
	}

	// digestAlgorithms: SET OF, exactly one SHA-256, absent parameters.
	if err := expectUniversal(children[1], tagSet, true); err != nil {
		return err
	}
	digestAlgs, err := parseSetOf(children[1].value)
	if err != nil {
		return err
	}
	if len(digestAlgs) != 1 {
		return fmt.Errorf("%w: exactly one digest algorithm allowed, got %d", ErrUnsupportedAlgorithm, len(digestAlgs))
	}
	if err := expectAlgorithmID(digestAlgs[0], oidSHA256); err != nil {
		return err
	}

	// encapContentInfo.
	if err := parseEncapContentInfo(children[2], wantContentType, obj); err != nil {
		return err
	}

	// certificates [0] IMPLICIT, required in RPKI.
	if err := expectContext(children[3], 0, true); err != nil {
		return err
	}
	certNodes, err := parseChildren(children[3].value)
	if err != nil {
		return err
	}
	if len(certNodes) == 0 {
		return errors.New("rpki: SignedData certificates field is empty")
	}
	certs := make([]*x509.Certificate, 0, len(certNodes))
	for _, cn := range certNodes {
		if err := expectUniversal(cn, tagSequence, true); err != nil {
			return err
		}
		cert, perr := x509.ParseCertificate(cn.raw)
		if perr != nil {
			return fmt.Errorf("rpki: embedded certificate is not valid DER: %w", perr)
		}
		certs = append(certs, cert)
	}

	idx := 4
	// crls [1] IMPLICIT must be absent in RPKI.
	if children[idx].isContext(1, true) {
		return errors.New("rpki: certificate revocation lists are forbidden in RPKI SignedData")
	}

	// signerInfos: SET OF, exactly one entry, DER ordering enforced.
	if err := expectUniversal(children[idx], tagSet, true); err != nil {
		return err
	}
	signerInfos, err := parseSetOf(children[idx].value)
	if err != nil {
		return err
	}
	if len(signerInfos) != 1 {
		return fmt.Errorf("rpki: exactly one SignerInfo allowed, got %d", len(signerInfos))
	}

	ee, err := parseSignerInfo(signerInfos[0], certs, obj)
	if err != nil {
		return err
	}
	obj.EECert = ee

	aki, err := authorityKeyIdentifier(ee)
	if err != nil {
		return err
	}
	obj.AKI = aki
	return nil
}

// authorityKeyIdentifier locates the AKI extension on an already parsed
// certificate and re-decodes its value with the strict DER decoder.
func authorityKeyIdentifier(cert *x509.Certificate) ([]byte, error) {
	for _, ext := range cert.Extensions {
		if ext.Id.String() == "2.5.29.35" {
			return extractAuthorityKeyIdentifier(ext.Value)
		}
	}
	return nil, errors.New("rpki: EE certificate lacks authority key identifier extension")
}

func parseEncapContentInfo(node *tlv, wantContentType []byte, obj *SignedObject) error {
	if err := expectUniversal(node, tagSequence, true); err != nil {
		return err
	}
	children, err := parseChildren(node.value)
	if err != nil {
		return err
	}
	if len(children) != 2 {
		return fmt.Errorf("%w: encapContentInfo must carry eContentType and eContent", ErrContentTypeMismatch)
	}
	if err := checkOID(children[0].value); err != nil {
		return err
	}
	if !oidEquals(children[0], wantContentType) {
		return ErrContentTypeMismatch
	}
	obj.ContentTypeOID = append([]byte(nil), children[0].value...)

	// eContent [0] EXPLICIT OCTET STRING, mandatory in RPKI.
	if err := expectContext(children[1], 0, true); err != nil {
		return err
	}
	wrapped, err := parseChildren(children[1].value)
	if err != nil {
		return err
	}
	if len(wrapped) != 1 {
		return errors.New("rpki: eContent wrapper must contain one OCTET STRING")
	}
	octets := wrapped[0]
	if err := expectUniversal(octets, tagOctetString, false); err != nil {
		return err
	}
	obj.EContent = append([]byte(nil), octets.value...)
	return nil
}

// expectAlgorithmID requires an AlgorithmIdentifier SEQUENCE whose OID
// equals want and whose parameters field is absent.
func expectAlgorithmID(node *tlv, want []byte) error {
	if err := expectUniversal(node, tagSequence, true); err != nil {
		return err
	}
	children, err := parseChildren(node.value)
	if err != nil {
		return err
	}
	if len(children) != 1 {
		return fmt.Errorf("%w: algorithm parameters must be absent", ErrUnsupportedAlgorithm)
	}
	if err := checkOID(children[0].value); err != nil {
		return err
	}
	if !oidEquals(children[0], want) {
		return fmt.Errorf("%w: unexpected algorithm", ErrUnsupportedAlgorithm)
	}
	return nil
}

func parseSignerInfo(node *tlv, certs []*x509.Certificate, obj *SignedObject) (*x509.Certificate, error) {
	if err := expectUniversal(node, tagSequence, true); err != nil {
		return nil, err
	}
	children, err := parseChildren(node.value)
	if err != nil {
		return nil, err
	}
	if len(children) != 6 && len(children) != 7 {
		return nil, errors.New("rpki: SignerInfo must contain 6 or 7 elements")
	}

	if err := expectUniversal(children[0], tagInteger, false); err != nil {
		return nil, err
	}
	version, err := parseDERInteger(children[0].value)
	if err != nil {
		return nil, err
	}
	if version.Cmp(big.NewInt(1)) != 0 {
		return nil, fmt.Errorf("%w: SignerInfo version=%s, want 1", ErrUnsupportedVersion, version)
	}

	// SID: issuerAndSerialNumber SEQUENCE { Name, CertificateSerialNumber }.
	sidIssuer, sidSerial, err := parseSID(children[1])
	if err != nil {
		return nil, err
	}

	if err := expectAlgorithmID(children[2], oidSHA256); err != nil {
		return nil, err
	}

	// signedAttrs [0] IMPLICIT SET, mandatory in RPKI.
	if err := expectContext(children[3], 0, true); err != nil {
		return nil, err
	}
	if err := parseSignedAttrs(children[3], obj); err != nil {
		return nil, err
	}

	if err := expectAlgorithmID(children[4], oidSHA256WithRSA); err != nil {
		return nil, err
	}

	if err := expectUniversal(children[5], tagOctetString, false); err != nil {
		return nil, err
	}
	if len(children[5].value) == 0 {
		return nil, errors.New("rpki: empty signature value")
	}
	obj.signature = append([]byte(nil), children[5].value...)

	if len(children) == 7 {
		return nil, ErrUnexpectedUnsignedAttr
	}

	// Locate the unique embedded certificate matching the SID.
	var ee *x509.Certificate
	for _, cert := range certs {
		if cert.SerialNumber.Cmp(sidSerial) == 0 && equalBytes(cert.RawIssuer, sidIssuer) {
			if ee != nil {
				return nil, errors.New("rpki: multiple embedded certificates match SignerInfo SID")
			}
			ee = cert
		}
	}
	if ee == nil {
		return nil, ErrCertificateNotFound
	}
	return ee, nil
}

func parseSID(node *tlv) (issuer []byte, serial *big.Int, err error) {
	if err := expectUniversal(node, tagSequence, true); err != nil {
		return nil, nil, err
	}
	children, err := parseChildren(node.value)
	if err != nil {
		return nil, nil, err
	}
	if len(children) != 2 {
		return nil, nil, errors.New("rpki: issuerAndSerialNumber must have 2 elements")
	}
	name := children[0]
	if err := expectUniversal(name, tagSequence, true); err != nil {
		return nil, nil, err
	}
	if err := expectUniversal(children[1], tagInteger, false); err != nil {
		return nil, nil, err
	}
	serial, err = parseDERInteger(children[1].value)
	if err != nil {
		return nil, nil, err
	}
	return name.raw, serial, nil
}

func parseSignedAttrs(implicitSet *tlv, obj *SignedObject) error {
	attrs, err := parseSetOf(implicitSet.value)
	if err != nil {
		return err
	}
	if len(attrs) == 0 {
		return ErrRequiredAttribute
	}

	// The signature is computed over the DER encoding of signedAttrs with
	// the IMPLICIT [0] tag replaced by the universal SET tag (RFC 5652 5.4).
	obj.signedAttrsSetDER = append([]byte{0x31}, implicitSet.raw[1:]...)

	seen := make(map[string]bool, len(attrs))
	var gotContentType, gotDigest, gotSigningTime bool
	for _, attr := range attrs {
		if err := expectUniversal(attr, tagSequence, true); err != nil {
			return err
		}
		parts, err := parseChildren(attr.value)
		if err != nil {
			return err
		}
		if len(parts) != 2 {
			return fmt.Errorf("%w: attribute must contain OID and value SET", ErrRequiredAttribute)
		}
		oidNode := parts[0]
		if err := checkOID(oidNode.value); err != nil {
			return err
		}
		oidKey := string(oidNode.value)
		if seen[oidKey] {
			return fmt.Errorf("%w: duplicate SignedAttribute", ErrRequiredAttribute)
		}
		seen[oidKey] = true

		if err := expectUniversal(parts[1], tagSet, true); err != nil {
			return err
		}
		values, err := parseChildren(parts[1].value)
		if err != nil {
			return err
		}
		if len(values) != 1 {
			return fmt.Errorf("%w: SignedAttribute must have exactly one value", ErrRequiredAttribute)
		}

		switch {
		case oidEquals(oidNode, oidAttrContentType):
			if err := checkOID(values[0].value); err != nil {
				return err
			}
			if !oidEquals(values[0], obj.ContentTypeOID) {
				return ErrContentTypeMismatch
			}
			gotContentType = true
		case oidEquals(oidNode, oidAttrMessageDigest):
			if err := expectUniversal(values[0], tagOctetString, false); err != nil {
				return ErrRequiredAttribute
			}
			obj.messageDigest = append([]byte(nil), values[0].value...)
			gotDigest = true
		case oidEquals(oidNode, oidAttrSigningTime):
			signingTime, err := parseUTCTime(values[0])
			if err != nil {
				return err
			}
			obj.SigningTime = signingTime
			gotSigningTime = true
		default:
			// RFC 6488 section 3: only contentType, messageDigest and
			// signingTime are permitted within signedAttrs.
			return ErrUnexpectedSignedAttr
		}
	}

	if !gotContentType || !gotDigest || !gotSigningTime {
		return fmt.Errorf("%w: contentType, messageDigest and signingTime are all required", ErrRequiredAttribute)
	}

	// messageDigest must equal SHA-256 of the actual eContent octets.
	sum := sha256.Sum256(obj.EContent)
	if !equalBytes(obj.messageDigest, sum[:]) {
		return ErrMessageDigestMismatch
	}
	return nil
}

// Verify performs the cryptographic checks on a parsed SignedObject:
// EE certificate validity window, optional parent CA chaining and the
// RSASSA-PKCS1-v1_5 with SHA-256 signature over signedAttrs.
func (o *SignedObject) Verify(opts VerifyOptions) error {
	now := opts.Now
	if now.IsZero() {
		now = time.Now().UTC()
	}
	if err := validateEECertificate(o.EECert, now, opts.ClockSkew); err != nil {
		return err
	}
	if opts.Parent != nil {
		if err := verifyAgainstCA(o.EECert, opts.Parent); err != nil {
			return err
		}
	}

	pub, ok := o.EECert.PublicKey.(*rsa.PublicKey)
	if !ok {
		return errors.New("rpki: only RSA EE keys are supported")
	}
	hashed := sha256.Sum256(o.signedAttrsSetDER)
	if err := rsa.VerifyPKCS1v15(pub, crypto.SHA256, hashed[:], o.signature); err != nil {
		return ErrSignature
	}
	return nil
}
