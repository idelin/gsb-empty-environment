package ct

import (
	"crypto/x509"
	"encoding/asn1"
	"encoding/binary"
	"fmt"
)

var (
	// OIDCTPoison is the X.509 extension OID for the CT poison extension.
	OIDCTPoison = asn1.ObjectIdentifier{1, 3, 6, 1, 4, 1, 11129, 2, 4, 3}

	// OIDSCTList is the X.509 extension OID for an embedded SCT list.
	OIDSCTList = asn1.ObjectIdentifier{1, 3, 6, 1, 4, 1, 11129, 2, 4, 2}
)

// LogID is the SHA-256 hash of a log's DER-encoded SubjectPublicKeyInfo.
type LogID [32]byte

// String returns the lower-case hexadecimal representation of the log ID.
func (id LogID) String() string {
	return fmt.Sprintf("%x", id[:])
}

// SCT is one v1 SignedCertificateTimestamp as encoded on the TLS wire.
//
// The DigitallySigned algorithm identifiers use the TLS 1.2 hash and
// signature algorithm values (SHA-256=4, RSA=1, ECDSA=3).
type SCT struct {
	Version            byte
	LogID              LogID
	Timestamp          uint64
	Extensions         []byte
	HashAlgorithm      byte
	SignatureAlgorithm byte
	Signature          []byte
}

// ParseSCT parses a single SCT body, excluding the outer per-entry length
// used by SignedCertificateTimestampList.
func ParseSCT(data []byte) (SCT, error) {
	var s SCT
	if len(data) < 1+32+8+2+1+1+2 {
		return s, malformed("SCT is too short")
	}

	pos := 0
	s.Version = data[pos]
	pos++
	if s.Version != VersionV1 {
		return SCT{}, fmt.Errorf("%w: %d", ErrUnsupportedVersion, s.Version)
	}

	copy(s.LogID[:], data[pos:pos+32])
	pos += 32

	s.Timestamp = binary.BigEndian.Uint64(data[pos : pos+8])
	pos += 8

	extLen := int(binary.BigEndian.Uint16(data[pos : pos+2]))
	pos += 2
	if extLen > len(data)-pos {
		return SCT{}, malformed("extensions length exceeds SCT")
	}
	if extLen > 0 {
		s.Extensions = append([]byte(nil), data[pos:pos+extLen]...)
	}
	pos += extLen

	if len(data)-pos < 4 {
		return SCT{}, malformed("missing DigitallySigned header")
	}
	s.HashAlgorithm = data[pos]
	pos++
	s.SignatureAlgorithm = data[pos]
	pos++

	sigLen := int(binary.BigEndian.Uint16(data[pos : pos+2]))
	pos += 2
	if sigLen > len(data)-pos {
		return SCT{}, malformed("signature length exceeds SCT")
	}
	s.Signature = append([]byte(nil), data[pos:pos+sigLen]...)
	pos += sigLen

	if pos != len(data) {
		return SCT{}, malformed("%d trailing bytes", len(data)-pos)
	}
	return s, nil
}

// ParseSCTList parses the TLS encoding of SignedCertificateTimestampList.
//
// The input is the extension value/content itself: a 16-bit list length,
// followed by zero or more 16-bit entry lengths and SCT bodies.
func ParseSCTList(data []byte) ([]SCT, error) {
	if len(data) < 2 {
		return nil, malformed("SCT list is too short")
	}
	listLen := int(binary.BigEndian.Uint16(data[:2]))
	if listLen != len(data)-2 {
		return nil, malformed("SCT list length %d does not match %d bytes", listLen, len(data)-2)
	}

	var scts []SCT
	pos := 2
	for pos < len(data) {
		if len(data)-pos < 2 {
			return nil, malformed("truncated SCT entry length")
		}
		sctLen := int(binary.BigEndian.Uint16(data[pos : pos+2]))
		pos += 2
		if sctLen > len(data)-pos {
			return nil, malformed("SCT entry length exceeds list")
		}
		sct, err := ParseSCT(data[pos : pos+sctLen])
		if err != nil {
			return nil, err
		}
		scts = append(scts, sct)
		pos += sctLen
	}
	return scts, nil
}

// ParseSignedCertificateTimestampList is an explicit alias for ParseSCTList.
func ParseSignedCertificateTimestampList(data []byte) ([]SCT, error) {
	return ParseSCTList(data)
}

// ParseSCTListExtension parses an X.509 extension value that contains a
// TLS-encoded SignedCertificateTimestampList. The outer ASN.1 OCTET STRING
// must already have been removed by the caller.
func ParseSCTListExtension(extValue []byte) ([]SCT, error) {
	return ParseSCTList(extValue)
}

// ParseSCTListFromCertificate returns the SCT list embedded in cert.
func ParseSCTListFromCertificate(cert *x509.Certificate) ([]SCT, error) {
	for _, ext := range cert.Extensions {
		if ext.Id.Equal(OIDSCTList) {
			return ParseSCTList(ext.Value)
		}
	}
	return nil, ErrSCTExtensionNotFound
}

// ParseSCTListFromDER parses an X.509 certificate and returns its embedded
// SCT list.
func ParseSCTListFromDER(certDER []byte) ([]SCT, error) {
	cert, err := x509.ParseCertificate(certDER)
	if err != nil {
		return nil, fmt.Errorf("ct: parse certificate: %w", err)
	}
	return ParseSCTListFromCertificate(cert)
}

// MarshalBinary encodes s as one SCT body, excluding the outer per-entry
// length used by SignedCertificateTimestampList.
func (s SCT) MarshalBinary() ([]byte, error) {
	if s.Version != VersionV1 {
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedVersion, s.Version)
	}
	if len(s.Extensions) > 0xffff {
		return nil, malformed("extensions exceed 65535 bytes")
	}
	if len(s.Signature) > 0xffff {
		return nil, malformed("signature exceeds 65535 bytes")
	}

	bodyLen := 1 + 32 + 8 + 2 + len(s.Extensions) + 1 + 1 + 2 + len(s.Signature)
	out := make([]byte, bodyLen)
	pos := 0
	out[pos] = s.Version
	pos++
	copy(out[pos:pos+32], s.LogID[:])
	pos += 32
	binary.BigEndian.PutUint64(out[pos:pos+8], s.Timestamp)
	pos += 8
	binary.BigEndian.PutUint16(out[pos:pos+2], uint16(len(s.Extensions)))
	pos += 2
	copy(out[pos:pos+len(s.Extensions)], s.Extensions)
	pos += len(s.Extensions)
	out[pos] = s.HashAlgorithm
	pos++
	out[pos] = s.SignatureAlgorithm
	pos++
	binary.BigEndian.PutUint16(out[pos:pos+2], uint16(len(s.Signature)))
	pos += 2
	copy(out[pos:pos+len(s.Signature)], s.Signature)
	return out, nil
}

// MarshalSCTList encodes scts in the TLS SignedCertificateTimestampList
// wire format.
func MarshalSCTList(scts []SCT) ([]byte, error) {
	var body []byte
	for i, sct := range scts {
		b, err := sct.MarshalBinary()
		if err != nil {
			return nil, fmt.Errorf("ct: marshal SCT %d: %w", i, err)
		}
		if len(b) > 0xffff {
			return nil, malformed("SCT %d exceeds 65535 bytes", i)
		}
		body = append(body, 0, 0)
		binary.BigEndian.PutUint16(body[len(body)-2:], uint16(len(b)))
		body = append(body, b...)
	}
	if len(body) > 0xffff {
		return nil, malformed("SCT list exceeds 65535 bytes")
	}
	out := make([]byte, 2+len(body))
	binary.BigEndian.PutUint16(out[:2], uint16(len(body)))
	copy(out[2:], body)
	return out, nil
}
