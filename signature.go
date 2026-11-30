package openpgp

import (
	"crypto/sha256"
	"crypto/sha512"
	"encoding/binary"
	"fmt"
	"hash"
	"time"
)

const (
	SigTypeBinary           uint8 = 0x00
	SigTypeText             uint8 = 0x01
	SigTypeGenericCert      uint8 = 0x10
	SigTypePersonaCert      uint8 = 0x11
	SigTypeCasualCert       uint8 = 0x12
	SigTypePositiveCert     uint8 = 0x13
	SigTypeSubkeyBinding    uint8 = 0x18
	SigTypePrimaryBinding   uint8 = 0x19
	SigTypeDirectKey        uint8 = 0x1f
	SigTypeKeyRevocation    uint8 = 0x20
	SigTypeSubkeyRevocation uint8 = 0x28
	SigTypeCertRevocation   uint8 = 0x30
)

const (
	PubKeyAlgoEdDSA   uint8 = 22
	PubKeyAlgoEd25519 uint8 = 27
)

const (
	HashAlgoSHA256 uint8 = 8
	HashAlgoSHA512 uint8 = 10
)

const (
	SubpacketSigCreationTime        uint8 = 2
	SubpacketSigExpirationTime      uint8 = 3
	SubpacketExportableCert         uint8 = 4
	SubpacketTrustSignature         uint8 = 5
	SubpacketRegularExpression      uint8 = 6
	SubpacketRevocable              uint8 = 7
	SubpacketKeyExpirationTime      uint8 = 9
	SubpacketPreferredSymmetric     uint8 = 11
	SubpacketRevocationKey          uint8 = 12
	SubpacketIssuerKeyID            uint8 = 16
	SubpacketNotationData           uint8 = 20
	SubpacketPreferredHash          uint8 = 21
	SubpacketPreferredCompression   uint8 = 22
	SubpacketKeyServerPrefs         uint8 = 23
	SubpacketPreferredKeyServer     uint8 = 24
	SubpacketPrimaryUserID          uint8 = 25
	SubpacketPolicyURI              uint8 = 26
	SubpacketKeyFlags               uint8 = 27
	SubpacketSignerUserID           uint8 = 28
	SubpacketRevocationReason       uint8 = 29
	SubpacketFeatures               uint8 = 30
	SubpacketSignatureTarget        uint8 = 31
	SubpacketEmbeddedSignature      uint8 = 32
	SubpacketIssuerFingerprint      uint8 = 33
	SubpacketPreferredAEAD          uint8 = 34
	SubpacketIntendedRecipient      uint8 = 35
	SubpacketAttestedCertifications uint8 = 37
	SubpacketKeyBlock               uint8 = 38
)

const (
	KeyFlagCertify        uint8 = 0x01
	KeyFlagSign           uint8 = 0x02
	KeyFlagEncryptComms   uint8 = 0x04
	KeyFlagEncryptStorage uint8 = 0x08
	KeyFlagAuthenticate   uint8 = 0x20
)

// Subpacket is one signature subpacket. Data contains the type-independent
// payload. Critical records the high bit of the subpacket type octet.
type Subpacket struct {
	Type     uint8
	Critical bool
	Data     []byte
}

// RevocationReason is the hashed reason-for-revocation subpacket.
type RevocationReason struct {
	Code uint8
	Text string
}

// Signature is a parsed, bounded v4 OpenPGP signature packet body.
//
// Fields such as CreationTime, KeyFlags, KeyExpirationSeconds and
// IssuerFingerprint are populated exclusively from the authenticated hashed
// subpacket area. UnhashedSubpackets is retained for inspection but is never
// used for security decisions.
type Signature struct {
	Version            uint8
	Type               uint8
	PublicKeyAlgorithm uint8
	HashAlgorithm      uint8

	HashedSubpacketsRaw   []byte
	UnhashedSubpacketsRaw []byte
	HashedSubpackets      []Subpacket
	UnhashedSubpackets    []Subpacket

	SignedHashPrefix  [2]byte
	SignatureMaterial []byte

	CreationTime           time.Time
	HasCreationTime        bool
	SignatureExpiration    uint32
	HasSignatureExpiration bool
	KeyExpirationSeconds   uint32
	HasKeyExpiration       bool
	KeyFlags               uint8
	HasKeyFlags            bool
	IssuerKeyID            uint64
	HasIssuerKeyID         bool
	IssuerFingerprint      []byte
	RevocationReason       *RevocationReason
	EmbeddedSignature      *Signature
}

// ParseSignature decodes exactly one Signature packet from data.
func ParseSignature(data []byte) (*Signature, error) {
	packets, err := DecodePackets(data)
	if err != nil {
		return nil, err
	}
	if len(packets) != 1 || packets[0].Header.Tag != TagSignature {
		return nil, fmt.Errorf("%w: expected exactly one signature packet", ErrMalformedPacket)
	}
	return ParseSignatureBody(packets[0].Body)
}

// ParseSignatureBody parses one complete v4 signature packet body.
func ParseSignatureBody(body []byte) (*Signature, error) {
	return parseSignatureBody(body, 0)
}

func parseSignatureBody(body []byte, depth int) (*Signature, error) {
	if depth > 1 {
		return nil, fmt.Errorf("%w: nested embedded signatures are forbidden", ErrMalformedPacket)
	}
	if len(body) < 10 {
		return nil, fmt.Errorf("%w: signature body is too short", ErrTruncatedPacket)
	}
	if body[0] != 4 {
		return nil, fmt.Errorf("%w: only v4 signatures are supported", ErrUnsupportedPacket)
	}

	s := &Signature{
		Version:            body[0],
		Type:               body[1],
		PublicKeyAlgorithm: body[2],
		HashAlgorithm:      body[3],
	}
	if s.PublicKeyAlgorithm != PubKeyAlgoEd25519 && s.PublicKeyAlgorithm != PubKeyAlgoEdDSA {
		return nil, fmt.Errorf("%w: public-key algorithm %d", ErrUnsupportedPacket, s.PublicKeyAlgorithm)
	}

	pos := 4
	hashedLen, err := consumeUint16(body, &pos)
	if err != nil {
		return nil, fmt.Errorf("hashed subpacket length: %w", err)
	}
	if int(hashedLen) > len(body)-pos {
		return nil, fmt.Errorf("%w: hashed subpacket area overruns signature body", ErrTruncatedPacket)
	}
	s.HashedSubpacketsRaw = cloneBytes(body[pos : pos+int(hashedLen)])
	pos += int(hashedLen)

	s.HashedSubpackets, err = parseSubpackets(s.HashedSubpacketsRaw)
	if err != nil {
		return nil, fmt.Errorf("hashed subpackets: %w", err)
	}

	unhashedLen, err := consumeUint16(body, &pos)
	if err != nil {
		return nil, fmt.Errorf("unhashed subpacket length: %w", err)
	}
	if int(unhashedLen) > len(body)-pos {
		return nil, fmt.Errorf("%w: unhashed subpacket area overruns signature body", ErrTruncatedPacket)
	}
	s.UnhashedSubpacketsRaw = cloneBytes(body[pos : pos+int(unhashedLen)])
	pos += int(unhashedLen)
	s.UnhashedSubpackets, err = parseSubpackets(s.UnhashedSubpacketsRaw)
	if err != nil {
		return nil, fmt.Errorf("unhashed subpackets: %w", err)
	}

	if err := checkSubpackets(s); err != nil {
		return nil, err
	}
	if len(body)-pos < 2 {
		return nil, fmt.Errorf("%w: missing signed-hash prefix", ErrTruncatedPacket)
	}
	copy(s.SignedHashPrefix[:], body[pos:pos+2])
	pos += 2

	s.SignatureMaterial, err = parseEdDSASignature(body[pos:], s.PublicKeyAlgorithm)
	if err != nil {
		return nil, err
	}
	return s, nil
}

func parseSubpackets(data []byte) ([]Subpacket, error) {
	var out []Subpacket
	for pos := 0; pos < len(data); {
		length, headerLen, err := readSubpacketLength(data[pos:])
		if err != nil {
			return nil, err
		}
		if length < 1 {
			return nil, fmt.Errorf("%w: zero-length signature subpacket", ErrMalformedPacket)
		}
		if length > len(data)-pos-headerLen {
			return nil, fmt.Errorf("%w: signature subpacket overruns its area", ErrTruncatedPacket)
		}
		typeOctet := data[pos+headerLen]
		start := pos + headerLen + 1
		end := pos + headerLen + length
		out = append(out, Subpacket{
			Type:     typeOctet & 0x7f,
			Critical: typeOctet&0x80 != 0,
			Data:     cloneBytes(data[start:end]),
		})
		pos += headerLen + length
	}
	return out, nil
}

func readSubpacketLength(data []byte) (length, headerLen int, err error) {
	if len(data) == 0 {
		return 0, 0, fmt.Errorf("%w: missing signature subpacket length", ErrTruncatedPacket)
	}
	first := data[0]
	switch {
	case first < 192:
		return int(first), 1, nil
	case first < 255:
		if len(data) < 2 {
			return 0, 0, fmt.Errorf("%w: missing second subpacket length octet", ErrTruncatedPacket)
		}
		return (int(first)-192)<<8 + int(data[1]) + 192, 2, nil
	default:
		if len(data) < 5 {
			return 0, 0, fmt.Errorf("%w: missing four-octet subpacket length", ErrTruncatedPacket)
		}
		n, err := uint32Length(binary.BigEndian.Uint32(data[1:5]))
		return n, 5, err
	}
}

func checkSubpackets(s *Signature) error {
	for _, area := range [][]Subpacket{s.HashedSubpackets, s.UnhashedSubpackets} {
		for _, sp := range area {
			if sp.Critical && !knownSubpacketType(sp.Type) {
				return fmt.Errorf("%w: type %d", ErrUnknownCriticalSubpacket, sp.Type)
			}
		}
	}

	hashedTypes := make(map[uint8]bool)
	for _, sp := range s.HashedSubpackets {
		hashedTypes[sp.Type] = true
	}
	unhashedTypes := make(map[uint8]bool)
	for _, sp := range s.UnhashedSubpackets {
		unhashedTypes[sp.Type] = true
	}
	for _, tag := range []uint8{
		SubpacketSigCreationTime,
		SubpacketSigExpirationTime,
		SubpacketKeyExpirationTime,
		SubpacketKeyFlags,
		SubpacketRevocationReason,
		SubpacketIssuerFingerprint,
	} {
		if unhashedTypes[tag] && !hashedTypes[tag] {
			return fmt.Errorf("%w: subpacket type %d appears only in the unhashed area", ErrUnauthenticatedSubpacket, tag)
		}
	}

	seenSingleton := make(map[uint8]bool)
	for _, sp := range s.HashedSubpackets {
		switch sp.Type {
		case SubpacketSigCreationTime:
			if err := requireUniqueSubpacket(seenSingleton, sp.Type); err != nil {
				return err
			}
			if len(sp.Data) != 4 {
				return fmt.Errorf("%w: signature creation time has length %d", ErrMalformedPacket, len(sp.Data))
			}
			s.CreationTime = time.Unix(int64(binary.BigEndian.Uint32(sp.Data)), 0).UTC()
			s.HasCreationTime = true

		case SubpacketSigExpirationTime:
			if err := requireUniqueSubpacket(seenSingleton, sp.Type); err != nil {
				return err
			}
			if len(sp.Data) != 4 {
				return fmt.Errorf("%w: signature expiration time has length %d", ErrMalformedPacket, len(sp.Data))
			}
			s.SignatureExpiration = binary.BigEndian.Uint32(sp.Data)
			s.HasSignatureExpiration = true

		case SubpacketKeyExpirationTime:
			if err := requireUniqueSubpacket(seenSingleton, sp.Type); err != nil {
				return err
			}
			if len(sp.Data) != 4 {
				return fmt.Errorf("%w: key expiration time has length %d", ErrMalformedPacket, len(sp.Data))
			}
			s.KeyExpirationSeconds = binary.BigEndian.Uint32(sp.Data)
			s.HasKeyExpiration = true

		case SubpacketKeyFlags:
			if err := requireUniqueSubpacket(seenSingleton, sp.Type); err != nil {
				return err
			}
			if len(sp.Data) < 1 {
				return fmt.Errorf("%w: empty key flags subpacket", ErrMalformedPacket)
			}
			s.KeyFlags = sp.Data[0]
			s.HasKeyFlags = true

		case SubpacketIssuerKeyID:
			if err := requireUniqueSubpacket(seenSingleton, sp.Type); err != nil {
				return err
			}
			if len(sp.Data) != 8 {
				return fmt.Errorf("%w: issuer key ID has length %d", ErrMalformedPacket, len(sp.Data))
			}
			s.IssuerKeyID = binary.BigEndian.Uint64(sp.Data)
			s.HasIssuerKeyID = true

		case SubpacketIssuerFingerprint:
			if err := requireUniqueSubpacket(seenSingleton, sp.Type); err != nil {
				return err
			}
			if len(sp.Data) != 21 || sp.Data[0] != 4 {
				return fmt.Errorf("%w: v4 issuer fingerprint must be 21 octets", ErrMalformedPacket)
			}
			s.IssuerFingerprint = cloneBytes(sp.Data[1:])

		case SubpacketRevocationReason:
			if err := requireUniqueSubpacket(seenSingleton, sp.Type); err != nil {
				return err
			}
			if len(sp.Data) < 1 {
				return fmt.Errorf("%w: empty revocation reason", ErrMalformedPacket)
			}
			s.RevocationReason = &RevocationReason{
				Code: sp.Data[0],
				Text: string(sp.Data[1:]),
			}

		case SubpacketEmbeddedSignature:
			if err := requireUniqueSubpacket(seenSingleton, sp.Type); err != nil {
				return err
			}
			embedded, err := parseSignatureBody(sp.Data, 1)
			if err != nil {
				return fmt.Errorf("embedded signature: %w", err)
			}
			s.EmbeddedSignature = embedded
		}
	}

	if !s.HasCreationTime {
		return fmt.Errorf("%w: missing hashed signature creation time", ErrUnauthenticatedSubpacket)
	}
	return nil
}

func requireUniqueSubpacket(seen map[uint8]bool, typ uint8) error {
	if seen[typ] {
		return fmt.Errorf("%w: duplicate hashed security subpacket type %d", ErrMalformedPacket, typ)
	}
	seen[typ] = true
	return nil
}

func knownSubpacketType(typ uint8) bool {
	switch typ {
	case SubpacketSigCreationTime,
		SubpacketSigExpirationTime,
		SubpacketKeyExpirationTime,
		SubpacketIssuerKeyID,
		SubpacketKeyFlags,
		SubpacketRevocationReason,
		SubpacketEmbeddedSignature,
		SubpacketIssuerFingerprint:
		return true
	default:
		return false
	}
}

func parseEdDSASignature(data []byte, algorithm uint8) ([]byte, error) {
	if algorithm == PubKeyAlgoEd25519 {
		if len(data) != 64 {
			return nil, fmt.Errorf("%w: Ed25519 native signature has %d octets", ErrMalformedPacket, len(data))
		}
		return cloneBytes(data), nil
	}

	var parts [][]byte
	pos := 0
	for pos < len(data) {
		if len(parts) == 2 {
			return nil, fmt.Errorf("%w: too many signature MPIs", ErrMalformedPacket)
		}
		part, consumed, err := parseMPI(data[pos:])
		if err != nil {
			return nil, err
		}
		if len(part) == 0 {
			return nil, fmt.Errorf("%w: empty signature MPI", ErrMalformedPacket)
		}
		parts = append(parts, part)
		pos += consumed
	}
	if pos != len(data) || len(parts) == 0 {
		return nil, fmt.Errorf("%w: incomplete signature MPI data", ErrTruncatedPacket)
	}

	if len(parts) != 2 {
		return nil, fmt.Errorf("%w: legacy EdDSA signature requires two MPIs", ErrMalformedPacket)
	}
	for _, part := range parts {
		if len(part) > 32 {
			return nil, fmt.Errorf("%w: Ed25519 signature component has %d octets", ErrMalformedPacket, len(part))
		}
	}
	out := make([]byte, 0, 64)
	out = append(out, leftPad(parts[0], 32)...)
	out = append(out, leftPad(parts[1], 32)...)
	return out, nil
}

func parseMPI(data []byte) ([]byte, int, error) {
	if len(data) < 2 {
		return nil, 0, fmt.Errorf("%w: missing MPI bit length", ErrTruncatedPacket)
	}
	bits := int(binary.BigEndian.Uint16(data[:2]))
	n := (bits + 7) / 8
	if n > len(data)-2 {
		return nil, 0, fmt.Errorf("%w: MPI body overruns signature", ErrTruncatedPacket)
	}
	value := cloneBytes(data[2 : 2+n])
	if bits > 0 && len(value) > 0 {
		excess := 8*len(value) - bits
		if excess > 7 || value[0]>>(8-excess) != 0 {
			return nil, 0, fmt.Errorf("%w: non-canonical MPI bit length", ErrMalformedPacket)
		}
	}
	return value, 2 + n, nil
}

func leftPad(in []byte, size int) []byte {
	out := make([]byte, size)
	copy(out[size-len(in):], in)
	return out
}

func consumeUint16(data []byte, pos *int) (uint16, error) {
	if len(data)-*pos < 2 {
		return 0, fmt.Errorf("%w: missing two-octet field", ErrTruncatedPacket)
	}
	v := binary.BigEndian.Uint16(data[*pos : *pos+2])
	*pos += 2
	return v, nil
}

func newDigest(hashAlgo uint8) (hash.Hash, error) {
	switch hashAlgo {
	case HashAlgoSHA256:
		return sha256.New(), nil
	case HashAlgoSHA512:
		return sha512.New(), nil
	default:
		return nil, fmt.Errorf("%w: hash algorithm %d", ErrUnsupportedPacket, hashAlgo)
	}
}

func (s *Signature) digest(signedData []byte) ([]byte, error) {
	h, err := newDigest(s.HashAlgorithm)
	if err != nil {
		return nil, err
	}
	h.Write(signedData)
	h.Write([]byte{s.Version, s.Type, s.PublicKeyAlgorithm, s.HashAlgorithm})

	var hashedLen [2]byte
	binary.BigEndian.PutUint16(hashedLen[:], uint16(len(s.HashedSubpacketsRaw)))
	h.Write(hashedLen[:])
	h.Write(s.HashedSubpacketsRaw)

	h.Write([]byte{0x04})
	var trailerLen [4]byte
	binary.BigEndian.PutUint32(trailerLen[:], uint32(len(s.HashedSubpacketsRaw)))
	h.Write(trailerLen[:])
	return h.Sum(nil), nil
}
