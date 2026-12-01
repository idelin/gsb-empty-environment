package ct

import (
	"bytes"
	"crypto/sha256"
	"crypto/x509"
	"encoding/asn1"
	"encoding/binary"
	"fmt"
)

type derField struct {
	tag     byte
	content []byte
	full    []byte
}

// parseDERField parses one DER TLV and returns its tag, content, and the
// remaining bytes. Only low-tag-number forms are needed for the
// TBSCertificate structures handled by this package.
func parseDERField(data []byte) (tag byte, content, rest []byte, err error) {
	if len(data) < 2 {
		return 0, nil, nil, fmt.Errorf("DER value is too short")
	}
	tag = data[0]
	if tag&0x1f == 0x1f {
		return 0, nil, nil, fmt.Errorf("high-tag-number DER form is unsupported")
	}

	lengthByte := data[1]
	pos := 2
	length := 0
	if lengthByte&0x80 == 0 {
		length = int(lengthByte)
	} else {
		n := int(lengthByte & 0x7f)
		if n == 0 {
			return 0, nil, nil, fmt.Errorf("indefinite DER length is forbidden")
		}
		if n > 4 || len(data) < 2+n {
			return 0, nil, nil, fmt.Errorf("invalid DER length")
		}
		for i := 0; i < n; i++ {
			length = length<<8 | int(data[2+i])
		}
		if length < 0x80 {
			return 0, nil, nil, fmt.Errorf("non-minimal DER length")
		}
		if n > 1 && data[2] == 0 {
			return 0, nil, nil, fmt.Errorf("non-minimal DER length")
		}
		pos += n
	}
	if length < 0 || length > len(data)-pos {
		return 0, nil, data, fmt.Errorf("DER length exceeds input")
	}
	return tag, data[pos : pos+length], data[pos+length:], nil
}

func splitDERSequence(content []byte) ([]derField, error) {
	var fields []derField
	rest := content
	for len(rest) > 0 {
		tag, fieldContent, tail, err := parseDERField(rest)
		if err != nil {
			return nil, err
		}
		consumed := len(rest) - len(tail)
		fields = append(fields, derField{
			tag:     tag,
			content: fieldContent,
			full:    rest[:consumed],
		})
		rest = tail
	}
	return fields, nil
}

func parseDERSequence(data []byte) ([]derField, error) {
	tag, content, rest, err := parseDERField(data)
	if err != nil {
		return nil, err
	}
	if tag != 0x30 {
		return nil, fmt.Errorf("expected DER SEQUENCE, got tag 0x%02x", tag)
	}
	if len(rest) != 0 {
		return nil, fmt.Errorf("trailing data after DER SEQUENCE")
	}
	return splitDERSequence(content)
}

func encodeDERLength(n int) []byte {
	if n < 0x80 {
		return []byte{byte(n)}
	}
	var buf [8]byte
	pos := len(buf)
	for n > 0 {
		pos--
		buf[pos] = byte(n)
		n >>= 8
	}
	out := make([]byte, 1+len(buf)-pos)
	out[0] = 0x80 | byte(len(buf)-pos)
	copy(out[1:], buf[pos:])
	return out
}

func encodeDERField(tag byte, content []byte) []byte {
	out := make([]byte, 0, 1+len(encodeDERLength(len(content)))+len(content))
	out = append(out, tag)
	out = append(out, encodeDERLength(len(content))...)
	out = append(out, content...)
	return out
}

// TBSCertificateDER accepts either a DER-encoded X.509 Certificate or a raw
// DER-encoded TBSCertificate and returns the raw TBSCertificate.
func TBSCertificateDER(certOrTBS []byte) ([]byte, error) {
	fields, err := parseDERSequence(certOrTBS)
	if err != nil {
		return nil, fmt.Errorf("ct: parse TBSCertificate input: %w", err)
	}
	if len(fields) == 0 {
		return nil, fmt.Errorf("ct: empty TBSCertificate input")
	}

	// A Certificate's first element is the TBSCertificate SEQUENCE. A
	// TBSCertificate itself starts with [0] version (0xa0) or an INTEGER
	// serialNumber (0x02). This distinction cannot be ambiguous.
	if fields[0].tag == 0x30 {
		return append([]byte(nil), fields[0].full...), nil
	}
	return append([]byte(nil), certOrTBS...), nil
}

// StripTBSCertificateExtensions removes the extensions whose OIDs are listed
// in oids from a raw DER TBSCertificate and re-encodes the result. All other
// certificate fields and non-removed extensions are copied byte-for-byte.
// If no extensions remain, the [3] extensions field is omitted.
func StripTBSCertificateExtensions(tbsDER []byte, oids []asn1.ObjectIdentifier) ([]byte, error) {
	fields, err := parseDERSequence(tbsDER)
	if err != nil {
		return nil, fmt.Errorf("ct: parse TBSCertificate: %w", err)
	}

	extIndex := -1
	for i, field := range fields {
		if field.tag == 0xa3 {
			if extIndex >= 0 {
				return nil, fmt.Errorf("ct: duplicate TBSCertificate extensions field")
			}
			extIndex = i
		}
	}
	if extIndex < 0 {
		return append([]byte(nil), tbsDER...), nil
	}

	innerTag, innerContent, innerRest, err := parseDERField(fields[extIndex].content)
	if err != nil {
		return nil, fmt.Errorf("ct: parse TBSCertificate extensions: %w", err)
	}
	if innerTag != 0x30 || len(innerRest) != 0 {
		return nil, fmt.Errorf("ct: malformed TBSCertificate extensions wrapper")
	}
	extensions, err := splitDERSequence(innerContent)
	if err != nil {
		return nil, fmt.Errorf("ct: parse extension list: %w", err)
	}

	kept := make([][]byte, 0, len(extensions))
	removedAny := false
	for i, ext := range extensions {
		if ext.tag != 0x30 {
			return nil, fmt.Errorf("ct: extension %d is not a SEQUENCE", i)
		}
		oid, err := extensionOID(ext.content)
		if err != nil {
			return nil, fmt.Errorf("ct: parse extension %d OID: %w", i, err)
		}
		if oidMatchesAny(oid, oids) {
			removedAny = true
			continue
		}
		kept = append(kept, ext.full)
	}
	if !removedAny {
		return append([]byte(nil), tbsDER...), nil
	}

	if len(kept) == 0 {
		var content []byte
		for i, field := range fields {
			if i == extIndex {
				continue
			}
			content = append(content, field.full...)
		}
		return encodeDERField(0x30, content), nil
	}

	var extContent []byte
	for _, ext := range kept {
		extContent = append(extContent, ext...)
	}
	newExtensions := encodeDERField(0x30, extContent)
	newWrapper := encodeDERField(0xa3, newExtensions)

	var content []byte
	for i, field := range fields {
		if i == extIndex {
			content = append(content, newWrapper...)
			continue
		}
		content = append(content, field.full...)
	}
	return encodeDERField(0x30, content), nil
}

func extensionOID(content []byte) (asn1.ObjectIdentifier, error) {
	fields, err := splitDERSequence(content)
	if err != nil {
		return nil, err
	}
	if len(fields) == 0 || fields[0].tag != 0x06 {
		return nil, fmt.Errorf("extension does not start with an OBJECT IDENTIFIER")
	}
	var oid asn1.ObjectIdentifier
	rest, err := asn1.Unmarshal(fields[0].full, &oid)
	if err != nil {
		return nil, err
	}
	if len(rest) != 0 {
		return nil, fmt.Errorf("trailing bytes in OBJECT IDENTIFIER")
	}
	return oid, nil
}

func oidMatchesAny(oid asn1.ObjectIdentifier, targets []asn1.ObjectIdentifier) bool {
	for _, target := range targets {
		if oid.Equal(target) {
			return true
		}
	}
	return false
}

// StripCTExtensions removes the CT poison and embedded SCT list extensions
// from a raw DER TBSCertificate and re-encodes it. This produces the
// canonical TBSCertificate used in a precert_entry signature payload.
func StripCTExtensions(tbsDER []byte) ([]byte, error) {
	return StripTBSCertificateExtensions(tbsDER, []asn1.ObjectIdentifier{OIDCTPoison, OIDSCTList})
}

// BuildPrecertTBS accepts a full precertificate/final certificate or a raw
// TBSCertificate and returns the CT-stripped TBSCertificate used in a
// precert_entry signature payload.
func BuildPrecertTBS(certOrTBS []byte) ([]byte, error) {
	tbs, err := TBSCertificateDER(certOrTBS)
	if err != nil {
		return nil, err
	}
	return StripCTExtensions(tbs)
}

// IssuerKeyHash computes the RFC 6962 issuer_key_hash from an issuer's
// DER-encoded SubjectPublicKeyInfo.
func IssuerKeyHash(spki []byte) [32]byte {
	return sha256.Sum256(spki)
}

// IssuerKeyHashFromCertificate computes the RFC 6962 issuer_key_hash from an
// issuer certificate.
func IssuerKeyHashFromCertificate(cert *x509.Certificate) [32]byte {
	return sha256.Sum256(cert.RawSubjectPublicKeyInfo)
}

// EntryType is the RFC 6962 LogEntryType.
type EntryType uint16

const (
	// X509Entry signs a DER-encoded leaf certificate directly.
	X509Entry EntryType = 0

	// PrecertEntry signs issuer_key_hash plus the CT-stripped
	// TBSCertificate.
	PrecertEntry EntryType = 1
)

// Entry identifies the log entry whose SCT signature is being verified.
//
// For X509Entry, CertificateDER must be the DER-encoded leaf certificate.
// For PrecertEntry, CertificateDER may be either the full precertificate/final
// certificate or its raw TBSCertificate; the CT poison and SCT list
// extensions are stripped before signing. IssuerKeyHash is the SHA-256 hash
// of the issuer's SubjectPublicKeyInfo.
type Entry struct {
	Type           EntryType
	CertificateDER []byte
	IssuerKeyHash  [32]byte
}

// NewX509Entry builds an x509_entry.
func NewX509Entry(certDER []byte) Entry {
	return Entry{Type: X509Entry, CertificateDER: certDER}
}

// NewPrecertEntry builds a precert_entry.
func NewPrecertEntry(certOrTBS []byte, issuerKeyHash [32]byte) Entry {
	return Entry{
		Type:           PrecertEntry,
		CertificateDER: certOrTBS,
		IssuerKeyHash:  issuerKeyHash,
	}
}

func appendUint16(dst []byte, v uint16) []byte {
	var buf [2]byte
	binary.BigEndian.PutUint16(buf[:], v)
	return append(dst, buf[:]...)
}

func appendUint64(dst []byte, v uint64) []byte {
	var buf [8]byte
	binary.BigEndian.PutUint64(buf[:], v)
	return append(dst, buf[:]...)
}

func signedDataPrefix(entryType EntryType, timestamp uint64, extensions []byte) ([]byte, error) {
	if len(extensions) > 0xffff {
		return nil, fmt.Errorf("ct: extensions exceed 65535 bytes")
	}
	out := make([]byte, 0, 1+1+8+2+len(extensions)+2)
	out = append(out, VersionV1, 0 /* signature_type: certificate_timestamp */)
	out = appendUint64(out, timestamp)
	out = appendUint16(out, uint16(entryType))
	out = appendUint16(out, uint16(len(extensions)))
	out = append(out, extensions...)
	return out, nil
}

// SignedDataForX509 builds the RFC 6962 signed payload for an x509_entry.
func SignedDataForX509(certDER []byte, timestamp uint64, extensions []byte) ([]byte, error) {
	if len(certDER) == 0 {
		return nil, fmt.Errorf("ct: empty x509_entry certificate")
	}
	if len(certDER) > 0xffff {
		return nil, fmt.Errorf("ct: certificate exceeds 65535 bytes")
	}
	prefix, err := signedDataPrefix(X509Entry, timestamp, extensions)
	if err != nil {
		return nil, err
	}
	out := prefix
	out = appendUint16(out, uint16(len(certDER)))
	out = append(out, certDER...)
	return out, nil
}

// SignedDataForPrecert builds the RFC 6962 signed payload for a
// precert_entry. The supplied certificate or TBSCertificate is stripped of
// the CT poison and SCT list extensions, re-encoded, and prefixed with the
// issuer_key_hash.
func SignedDataForPrecert(certOrTBS []byte, issuerKeyHash [32]byte, timestamp uint64, extensions []byte) ([]byte, error) {
	tbs, err := BuildPrecertTBS(certOrTBS)
	if err != nil {
		return nil, err
	}
	if len(tbs) > 0xffff {
		return nil, fmt.Errorf("ct: precert TBSCertificate exceeds 65535 bytes")
	}
	if len(extensions) > 0xffff {
		return nil, fmt.Errorf("ct: extensions exceed 65535 bytes")
	}
	out := make([]byte, 0, 1+1+8+2+32+2+len(tbs)+2+len(extensions))
	out = append(out, VersionV1, 0 /* signature_type: certificate_timestamp */)
	out = appendUint64(out, timestamp)
	out = appendUint16(out, uint16(PrecertEntry))
	out = append(out, issuerKeyHash[:]...)
	out = appendUint16(out, uint16(len(tbs)))
	out = append(out, tbs...)
	out = appendUint16(out, uint16(len(extensions)))
	out = append(out, extensions...)
	return out, nil
}

// SignedData builds the signature payload for this entry using the SCT
// timestamp and extensions.
func (e Entry) SignedData(timestamp uint64, extensions []byte) ([]byte, error) {
	switch e.Type {
	case X509Entry:
		if len(e.CertificateDER) == 0 {
			return nil, fmt.Errorf("ct: empty x509_entry certificate")
		}
		return SignedDataForX509(e.CertificateDER, timestamp, extensions)
	case PrecertEntry:
		if len(e.CertificateDER) == 0 {
			return nil, fmt.Errorf("ct: empty precert_entry certificate")
		}
		return SignedDataForPrecert(e.CertificateDER, e.IssuerKeyHash, timestamp, extensions)
	default:
		return nil, fmt.Errorf("ct: unknown entry type %d", e.Type)
	}
}

// Equal reports whether two entries encode the same payload for the given
// timestamp and extensions. It is primarily useful for checking that a
// precertificate and final certificate reconstruct identical signed data.
func (e Entry) Equal(other Entry, timestamp uint64, extensions []byte) bool {
	a, err := e.SignedData(timestamp, extensions)
	if err != nil {
		return false
	}
	b, err := other.SignedData(timestamp, extensions)
	if err != nil {
		return false
	}
	return bytes.Equal(a, b)
}
