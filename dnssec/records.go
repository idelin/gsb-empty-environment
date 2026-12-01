package dnssec

import (
	"crypto/sha1"
	"crypto/sha256"
	"crypto/sha512"
	"crypto/subtle"
	"encoding/binary"
	"fmt"
)

// DNSKEY algorithms. Only modern signatures are accepted by the default policy.
const (
	AlgRSAMD5           uint8 = 1
	AlgDSA              uint8 = 3
	AlgRSASHA1          uint8 = 5
	AlgDSANSEC3SHA1     uint8 = 6
	AlgRSASHA1NSEC3SHA1 uint8 = 7
	AlgRSASHA256        uint8 = 8
	AlgRSASHA512        uint8 = 10
	AlgECDSAP256SHA256  uint8 = 12
	AlgECDSAP384SHA384  uint8 = 13
	AlgED25519          uint8 = 14
)

// DS digest types.
const (
	DigestSHA1   uint8 = 1
	DigestSHA256 uint8 = 2
	DigestSHA384 uint8 = 4
)

// NSEC3 hash algorithm.
const NSEC3HashSHA1 uint8 = 1

// DNSKEY flag masks in host byte order as represented by the 16-bit field.
const (
	DNSKEYFlagZone uint16 = 0x0100
	DNSKEYFlagSEP  uint16 = 0x0001
)

// DNSKEY is a parsed DNSKEY RDATA.
type DNSKEY struct {
	Flags     uint16
	Protocol  uint8
	Algorithm uint8
	PublicKey []byte
	KeyTag    uint16
}

// DS is a parsed DS RDATA.
type DS struct {
	KeyTag     uint16
	Algorithm  uint8
	DigestType uint8
	Digest     []byte
}

// RRSIG is a parsed RRSIG RDATA with the signature separated.
type RRSIG struct {
	TypeCovered uint16
	Algorithm   uint8
	Labels      uint8
	OriginalTTL uint32
	Expiration  uint32
	Inception   uint32
	KeyTag      uint16
	SignerName  string
	SignerWire  []byte
	Signature   []byte
}

// ParseDNSKEY parses a DNSKEY RR.
func ParseDNSKEY(rr *RR) (*DNSKEY, error) {
	if rr == nil {
		return nil, fmt.Errorf("%w: nil DNSKEY RR", ErrMalformedMessage)
	}
	if rr.Type != TypeDNSKEY {
		return nil, fmt.Errorf("%w: expected DNSKEY type %d, got %d", ErrMalformedMessage, TypeDNSKEY, rr.Type)
	}
	if len(rr.RData) < 4 {
		return nil, fmt.Errorf("%w: DNSKEY RDATA too short", ErrTruncated)
	}
	key := &DNSKEY{
		Flags:     binary.BigEndian.Uint16(rr.RData[0:2]),
		Protocol:  rr.RData[2],
		Algorithm: rr.RData[3],
		PublicKey: append([]byte(nil), rr.RData[4:]...),
	}
	if key.Protocol != 3 {
		return nil, fmt.Errorf("%w: DNSKEY protocol %d is not 3", ErrMalformedMessage, key.Protocol)
	}
	key.KeyTag = DNSKEYKeyTag(rr.RData)
	return key, nil
}

// ParseDS parses a DS RR.
func ParseDS(rr *RR) (*DS, error) {
	if rr == nil {
		return nil, fmt.Errorf("%w: nil DS RR", ErrMalformedMessage)
	}
	if rr.Type != TypeDS {
		return nil, fmt.Errorf("%w: expected DS type %d, got %d", ErrMalformedMessage, TypeDS, rr.Type)
	}
	if len(rr.RData) < 4 {
		return nil, fmt.Errorf("%w: DS RDATA too short", ErrTruncated)
	}
	ds := &DS{
		KeyTag:     binary.BigEndian.Uint16(rr.RData[0:2]),
		Algorithm:  rr.RData[2],
		DigestType: rr.RData[3],
		Digest:     append([]byte(nil), rr.RData[4:]...),
	}
	expectedLength, err := DSDigestLength(ds.DigestType)
	if err != nil {
		return nil, err
	}
	if len(ds.Digest) != expectedLength {
		return nil, fmt.Errorf("%w: DS digest length %d for type %d", ErrMalformedMessage, len(ds.Digest), ds.DigestType)
	}
	return ds, nil
}

// DSDigestLength returns the digest size for a DS digest type.
func DSDigestLength(digestType uint8) (int, error) {
	switch digestType {
	case DigestSHA1:
		return sha1.Size, nil
	case DigestSHA256:
		return sha256.Size, nil
	case DigestSHA384:
		return sha512.Size384, nil
	default:
		return 0, fmt.Errorf("%w: DS digest type %d", ErrUnsupportedAlgorithm, digestType)
	}
}

// DNSKEYDigest computes the DS digest of DNSKEY RDATA.
func DNSKEYDigest(dnskeyRData []byte, digestType uint8) ([]byte, error) {
	switch digestType {
	case DigestSHA1:
		sum := sha1.Sum(dnskeyRData)
		return sum[:], nil
	case DigestSHA256:
		sum := sha256.Sum256(dnskeyRData)
		return sum[:], nil
	case DigestSHA384:
		sum := sha512.Sum384(dnskeyRData)
		return sum[:], nil
	default:
		return nil, fmt.Errorf("%w: DS digest type %d", ErrUnsupportedAlgorithm, digestType)
	}
}

// MatchesDNSKEY reports whether a DS record binds the supplied DNSKEY RDATA.
func (d *DS) MatchesDNSKEY(dnskey *DNSKEY, dnskeyRR *RR) bool {
	if d == nil || dnskey == nil || dnskeyRR == nil {
		return false
	}
	if d.KeyTag != dnskey.KeyTag || d.Algorithm != dnskey.Algorithm {
		return false
	}
	digest, err := DNSKEYDigest(dnskeyRR.RData, d.DigestType)
	if err != nil {
		return false
	}
	return subtle.ConstantTimeCompare(digest, d.Digest) == 1
}

// DNSKEYKeyTag implements the RFC 4034 Appendix B 16-bit checksum over DNSKEY RDATA.
func DNSKEYKeyTag(rdata []byte) uint16 {
	var sum uint32
	for index := 0; index < len(rdata); index += 2 {
		if index+1 < len(rdata) {
			sum += uint32(rdata[index])<<8 | uint32(rdata[index+1])
		} else {
			sum += uint32(rdata[index]) << 8
		}
	}
	sum = (sum & 0xffff) + (sum >> 16)
	sum = (sum & 0xffff) + (sum >> 16)
	return uint16(sum)
}

// ParseRRSIG parses an RRSIG RR using the complete message for compression pointers.
func (m *Message) ParseRRSIG(rr *RR) (*RRSIG, error) {
	if m == nil {
		return nil, fmt.Errorf("%w: nil message", ErrMalformedMessage)
	}
	return parseRRSIG(rr, m.Data, rr.RDataOffset)
}

// ParseRRSIGFromRR parses an RRSIG whose signer name is uncompressed inside RDATA.
func ParseRRSIGFromRR(rr *RR) (*RRSIG, error) {
	return parseRRSIG(rr, rr.RData, 0)
}

func parseRRSIG(rr *RR, base []byte, baseOffset int) (*RRSIG, error) {
	if rr == nil {
		return nil, fmt.Errorf("%w: nil RRSIG RR", ErrMalformedMessage)
	}
	if rr.Type != TypeRRSIG {
		return nil, fmt.Errorf("%w: expected RRSIG type %d, got %d", ErrMalformedMessage, TypeRRSIG, rr.Type)
	}
	rd := rr.RData
	if len(rd) < 18 {
		return nil, fmt.Errorf("%w: RRSIG fixed RDATA too short", ErrTruncated)
	}
	signerStart := baseOffset + 18
	if signerStart < baseOffset || signerStart >= len(base) {
		return nil, fmt.Errorf("%w: RRSIG signer name offset", ErrTruncated)
	}
	signerRaw, nameEndAbsolute, err := ParseName(base, signerStart)
	if err != nil {
		return nil, fmt.Errorf("RRSIG signer: %w", err)
	}
	nameEndRelative := nameEndAbsolute - baseOffset
	if nameEndRelative < 18 || nameEndRelative > len(rd) {
		return nil, fmt.Errorf("%w: RRSIG signature boundary", ErrTruncated)
	}
	signature := append([]byte(nil), rd[nameEndRelative:]...)
	if len(signature) == 0 {
		return nil, fmt.Errorf("%w: empty RRSIG signature", ErrMalformedMessage)
	}
	return &RRSIG{
		TypeCovered: binary.BigEndian.Uint16(rd[0:2]),
		Algorithm:   rd[2],
		Labels:      rd[3],
		OriginalTTL: binary.BigEndian.Uint32(rd[4:8]),
		Expiration:  binary.BigEndian.Uint32(rd[8:12]),
		Inception:   binary.BigEndian.Uint32(rd[12:16]),
		KeyTag:      binary.BigEndian.Uint16(rd[16:18]),
		SignerName:  NameToPresentation(signerRaw),
		SignerWire:  CanonicalNameWire(signerRaw),
		Signature:   signature,
	}, nil
}
