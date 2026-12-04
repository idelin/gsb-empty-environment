package est

import (
	"crypto/x509"
	"encoding/asn1"
	"encoding/base64"
	"errors"
	"fmt"
	"unicode/utf16"
)

var (
	// ErrNoChallengePassword is returned when a PKCS #10 CSR does not carry
	// a challengePassword attribute (OID 1.2.840.113549.1.9.7).
	ErrNoChallengePassword = errors.New("est: csr missing challengePassword attribute")

	errMalformedChallengePassword = errors.New("est: malformed challengePassword attribute")
)

// ParseCSR parses a PKCS #10 certification request submitted to /simpleenroll
// or /simplereenroll. The input is accepted as raw ASN.1 DER or in any of the
// standard Base64 transport encodings (with or without padding, MIME or URL
// alphabet, including embedded line breaks). The CSR signature is verified.
func ParseCSR(encoded []byte) (*x509.CertificateRequest, error) {
	if csr, err := x509.ParseCertificateRequest(encoded); err == nil {
		if checkErr := csr.CheckSignature(); checkErr != nil {
			return nil, fmt.Errorf("est: csr signature check: %w", checkErr)
		}
		return csr, nil
	} else {
		der, decodeErr := decodeBase64DER(encoded)
		if decodeErr != nil {
			return nil, fmt.Errorf("est: parse csr: not valid DER (%v) and base64 decode failed: %w", err, decodeErr)
		}
		csr, parseErr := x509.ParseCertificateRequest(der)
		if parseErr != nil {
			return nil, fmt.Errorf("est: parse base64-decoded csr: %w", parseErr)
		}
		if checkErr := csr.CheckSignature(); checkErr != nil {
			return nil, fmt.Errorf("est: csr signature check: %w", checkErr)
		}
		return csr, nil
	}
}

// decodeBase64DER attempts every commonly used Base64 alphabet/padding
// combination and returns the first successfully decoded payload.
func decodeBase64DER(data []byte) ([]byte, error) {
	encodings := []*base64.Encoding{
		base64.StdEncoding,
		base64.RawStdEncoding,
		base64.URLEncoding,
		base64.RawURLEncoding,
	}
	var lastErr error
	for _, enc := range encodings {
		decoded, err := enc.DecodeString(string(stripLineBreak(data)))
		if err != nil {
			lastErr = err
			continue
		}
		return decoded, nil
	}
	return nil, fmt.Errorf("est: base64 decode: %w", lastErr)
}

func stripLineBreak(data []byte) []byte {
	out := data[:0:0]
	for _, b := range data {
		if b != '\n' && b != '\r' {
			out = append(out, b)
		}
	}
	return out
}

// ChallengePassword extracts the challengePassword attribute (RFC 2985,
// OID 1.2.840.113549.1.9.7) from a parsed CSR. The attribute value is decoded
// as a DirectoryString-style choice (UTF8String, PrintableString, IA5String,
// T61String or BMPString).
func ChallengePassword(csr *x509.CertificateRequest) (string, error) {
	if csr == nil {
		return "", errors.New("est: nil certificate request")
	}
	attrs, err := parseRawAttributes(csr.RawTBSCertificateRequest)
	if err != nil {
		return "", err
	}
	for _, attr := range attrs {
		if !attr.Type.Equal(oidChallengePassword) {
			continue
		}
		if len(attr.Values) == 0 {
			return "", fmt.Errorf("%w: empty value set", errMalformedChallengePassword)
		}
		value, err := decodeDirectoryString(attr.Values[0])
		if err != nil {
			return "", fmt.Errorf("%w: %v", errMalformedChallengePassword, err)
		}
		return value, nil
	}
	return "", ErrNoChallengePassword
}

// decodeDirectoryString decodes the ASN.1 string types permitted by the
// PKCS #9 challengePassword DirectoryString choice.
func decodeDirectoryString(raw asn1.RawValue) (string, error) {
	if raw.Class != asn1.ClassUniversal {
		return "", fmt.Errorf("unexpected string class %d", raw.Class)
	}
	switch raw.Tag {
	case asn1.TagUTF8String, asn1.TagPrintableString,
		asn1.TagIA5String, asn1.TagT61String:
		return string(raw.Bytes), nil
	case asn1.TagBMPString:
		if len(raw.Bytes)%2 != 0 {
			return "", errors.New("BMPString has odd length")
		}
		runes := make([]uint16, len(raw.Bytes)/2)
		for i := range runes {
			runes[i] = uint16(raw.Bytes[2*i])<<8 | uint16(raw.Bytes[2*i+1])
		}
		return string(utf16.Decode(runes)), nil
	default:
		return "", fmt.Errorf("unsupported string tag %d", raw.Tag)
	}
}
