package est

import (
	"bytes"
	"crypto/x509"
	"encoding/asn1"
	"errors"
	"fmt"
	"net"
	"net/url"
)

var (
	// ErrSubjectMismatch is returned when a reenrollment CSR carries a Subject
	// different from the client's current mTLS certificate.
	ErrSubjectMismatch = errors.New("est: reenroll subject differs from current client certificate")

	// ErrUnauthorizedSAN is returned when a reenrollment CSR adds a Subject
	// Alternative Name not present in the current client certificate.
	ErrUnauthorizedSAN = errors.New("est: reenroll csr contains unauthorized subjectAltName entries")

	// ErrWeakSignature is returned when the CSR uses an unrecognized or weak
	// signature algorithm (for example SHA-1 based algorithms).
	ErrWeakSignature = errors.New("est: weak or unrecognized signature algorithm")

	// ErrSignatureDowngrade is returned when the CSR uses a weaker hash
	// signature algorithm than the current client certificate.
	ErrSignatureDowngrade = errors.New("est: signature algorithm downgrade detected")

	// ErrInvalidSignature is returned when the CSR self-signature does not
	// verify, including any tampered reenrollment request.
	ErrInvalidSignature = errors.New("est: invalid csr signature")
)

// ReenrollOptions controls reenrollment verification.
type ReenrollOptions struct {
	// CSR is the new PKCS #10 request submitted to /simplereenroll.
	CSR *x509.CertificateRequest
	// ClientCertificate is the certificate presented on the mTLS connection.
	ClientCertificate *x509.Certificate
	// TLSUnique is the tls-unique channel binding (RFC 5929) of the mTLS
	// connection. When non-nil, the CSR challengePassword must match it.
	TLSUnique []byte
}

// VerifyReenroll authorizes a /simplereenroll request per RFC 7030
// Section 3.2.3. It enforces:
//
//   - a valid CSR self-signature,
//   - a channel-bound challengePassword matching the mTLS session,
//   - Subject equality with the current client certificate,
//   - no new SubjectAltName values beyond those in the current certificate,
//   - no weak signature algorithm and no hash-strength downgrade.
//
// All detected violations are joined with errors.Join.
func VerifyReenroll(opts ReenrollOptions) error {
	if opts.CSR == nil {
		return errors.New("est: reenroll: nil csr")
	}
	if opts.ClientCertificate == nil {
		return errors.New("est: reenroll: nil client certificate")
	}

	var violations []error

	if err := opts.CSR.CheckSignature(); err != nil {
		violations = append(violations, fmt.Errorf("%w: %v", ErrInvalidSignature, err))
	}

	if len(opts.TLSUnique) == 0 {
		violations = append(violations, ErrEmptyChannelBinding)
	} else if err := VerifyCSRChannelBinding(opts.CSR, opts.TLSUnique); err != nil {
		violations = append(violations, err)
	}

	if err := verifySubject(opts.CSR, opts.ClientCertificate); err != nil {
		violations = append(violations, err)
	}

	if err := verifySANs(opts.CSR, opts.ClientCertificate); err != nil {
		violations = append(violations, err)
	}

	if err := verifySignatureStrength(opts.CSR, opts.ClientCertificate); err != nil {
		violations = append(violations, err)
	}

	return errors.Join(violations...)
}

// rdnSequence mirrors the Subject structure: SEQUENCE OF SET OF
// AttributeTypeAndValue. Each element is the raw SET OF ATV TLV and is
// decoded in a second pass because encoding/asn1 applies the `set` field tag
// as an override on unmarshal as well as marshal.
type rdnSequence []asn1.RawValue

type rdnAttribute struct {
	Type  asn1.ObjectIdentifier
	Value asn1.RawValue
}

func decodeRDNSequence(raw []byte) (rdnSequence, error) {
	var sets rdnSequence
	if _, err := asn1.Unmarshal(raw, &sets); err != nil {
		return nil, err
	}
	return sets, nil
}

func verifySubject(csr *x509.CertificateRequest, cert *x509.Certificate) error {
	if bytes.Equal(csr.RawSubject, cert.RawSubject) {
		return nil
	}

	// Fall back to semantic comparison so different but equivalent DER
	// encodings (for example PrintableString vs UTF8String) still compare equal.
	csrSets, err := decodeRDNSequence(csr.RawSubject)
	if err != nil {
		return fmt.Errorf("%w: %v", ErrSubjectMismatch, err)
	}
	certSets, err := decodeRDNSequence(cert.RawSubject)
	if err != nil {
		return fmt.Errorf("%w: %v", ErrSubjectMismatch, err)
	}
	if !rdnSequencesEqual(csrSets, certSets) {
		return ErrSubjectMismatch
	}
	return nil
}

func rdnSequencesEqual(a, b rdnSequence) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		leftAttrs, leftErr := decodeAttributeSet(a[i])
		rightAttrs, rightErr := decodeAttributeSet(b[i])
		if leftErr != nil || rightErr != nil {
			return false
		}
		if len(leftAttrs) != len(rightAttrs) {
			return false
		}
		for j := range leftAttrs {
			x, y := leftAttrs[j], rightAttrs[j]
			if !x.Type.Equal(y.Type) {
				return false
			}
			if !attributeValuesEqual(x.Value, y.Value) {
				return false
			}
		}
	}
	return true
}

func decodeAttributeSet(set asn1.RawValue) ([]rdnAttribute, error) {
	var attrs []rdnAttribute
	rest := set.Bytes
	for len(rest) > 0 {
		var attr rdnAttribute
		var parseErr error
		rest, parseErr = asn1.Unmarshal(rest, &attr)
		if parseErr != nil {
			return nil, parseErr
		}
		attrs = append(attrs, attr)
	}
	return attrs, nil
}

func attributeValuesEqual(a, b asn1.RawValue) bool {
	if a.Class == asn1.ClassUniversal && b.Class == asn1.ClassUniversal && isStringTag(a.Tag) && isStringTag(b.Tag) {
		left, errLeft := decodeDirectoryString(a)
		right, errRight := decodeDirectoryString(b)
		if errLeft == nil && errRight == nil {
			return left == right
		}
	}
	return bytes.Equal(a.FullBytes, b.FullBytes)
}

func isStringTag(tag int) bool {
	switch tag {
	case asn1.TagUTF8String, asn1.TagPrintableString,
		asn1.TagIA5String, asn1.TagT61String, asn1.TagBMPString:
		return true
	default:
		return false
	}
}

// verifySANs ensures every SAN in the new CSR is already authorized by the
// current client certificate. Dropping names is allowed; adding names is not.
func verifySANs(csr *x509.CertificateRequest, cert *x509.Certificate) error {
	var unauthorized []string

	for _, name := range csr.DNSNames {
		if !containsString(cert.DNSNames, name) {
			unauthorized = append(unauthorized, "DNS:"+name)
		}
	}
	for _, name := range csr.EmailAddresses {
		if !containsString(cert.EmailAddresses, name) {
			unauthorized = append(unauthorized, "email:"+name)
		}
	}
	for _, ip := range csr.IPAddresses {
		if !containsIP(cert.IPAddresses, ip) {
			unauthorized = append(unauthorized, "IP:"+ip.String())
		}
	}
	for _, uri := range csr.URIs {
		if !containsURI(cert.URIs, uri) {
			unauthorized = append(unauthorized, "URI:"+uri.String())
		}
	}

	if len(unauthorized) > 0 {
		return fmt.Errorf("%w: %v", ErrUnauthorizedSAN, unauthorized)
	}
	return nil
}

func containsString(list []string, target string) bool {
	for _, item := range list {
		if item == target {
			return true
		}
	}
	return false
}

func containsIP(list []net.IP, target net.IP) bool {
	for _, item := range list {
		if item.Equal(target) {
			return true
		}
	}
	return false
}

func containsURI(list []*url.URL, target *url.URL) bool {
	for _, item := range list {
		if item.String() == target.String() {
			return true
		}
	}
	return false
}

// signatureStrength ranks hash strength. Ed25519 sits alongside the SHA-384
// tier. Unknown or SHA-1 based algorithms rank at zero and are rejected.
func signatureStrength(algo x509.SignatureAlgorithm) (int, bool) {
	switch algo {
	case x509.SHA256WithRSA, x509.ECDSAWithSHA256, x509.DSAWithSHA256:
		return 2, true
	case x509.SHA384WithRSA, x509.ECDSAWithSHA384:
		return 3, true
	case x509.SHA512WithRSA, x509.ECDSAWithSHA512:
		return 4, true
	case x509.SHA256WithRSAPSS, x509.SHA384WithRSAPSS, x509.SHA512WithRSAPSS:
		return pssStrength(algo), true
	case x509.PureEd25519:
		return 5, true
	default:
		return 0, false
	}
}

func pssStrength(algo x509.SignatureAlgorithm) int {
	switch algo {
	case x509.SHA256WithRSAPSS:
		return 2
	case x509.SHA384WithRSAPSS:
		return 3
	default:
		return 4
	}
}

func verifySignatureStrength(csr *x509.CertificateRequest, cert *x509.Certificate) error {
	csrStrength, csrOK := signatureStrength(csr.SignatureAlgorithm)
	if !csrOK {
		return fmt.Errorf("%w: csr algorithm %s", ErrWeakSignature, csr.SignatureAlgorithm)
	}

	certStrength, certOK := signatureStrength(cert.SignatureAlgorithm)
	if !certOK {
		// The existing certificate cannot be used as a downgrade baseline; the
		// CSR still passes the minimum-strength check above.
		return nil
	}
	if csrStrength < certStrength {
		return fmt.Errorf("%w: csr %s (%d) weaker than certificate %s (%d)",
			ErrSignatureDowngrade, csr.SignatureAlgorithm, csrStrength,
			cert.SignatureAlgorithm, certStrength)
	}
	return nil
}
