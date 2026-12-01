package openpgp

import (
	"bytes"
	"crypto"
	"crypto/dsa"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/rsa"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/sha512"
	"crypto/subtle"
	"encoding/binary"
	"fmt"
	"hash"
	"math/big"
	"time"
)

// SignatureType is the OpenPGP signature type octet.
type SignatureType uint8

const (
	SigTypeBinary               SignatureType = 0x00
	SigTypeText                 SignatureType = 0x01
	SigTypeStandalone           SignatureType = 0x02
	SigTypeGenericCert          SignatureType = 0x10
	SigTypePersonaCert          SignatureType = 0x11
	SigTypeCasualCert           SignatureType = 0x12
	SigTypePositiveCert         SignatureType = 0x13
	SigTypeSubkeyBinding        SignatureType = 0x18
	SigTypePrimaryKeyBinding    SignatureType = 0x19
	SigTypeDirectKey            SignatureType = 0x1f
	SigTypeKeyRevocation        SignatureType = 0x20
	SigTypeSubkeyRevocation     SignatureType = 0x28
	SigTypeCertificationRevoked SignatureType = 0x30
)

// PublicKeyAlgorithm is the OpenPGP public-key algorithm identifier.
type PublicKeyAlgorithm uint8

const (
	PubKeyRSAEncryptOrSign PublicKeyAlgorithm = 1
	PubKeyRSAEncryptOnly   PublicKeyAlgorithm = 2
	PubKeyRSASignOnly      PublicKeyAlgorithm = 3
	PubKeyElgamalEncrypt   PublicKeyAlgorithm = 16
	PubKeyDSA              PublicKeyAlgorithm = 17
	PubKeyECDH             PublicKeyAlgorithm = 18
	PubKeyECDSA            PublicKeyAlgorithm = 19
	PubKeyElgamalSign      PublicKeyAlgorithm = 20
	PubKeyEdDSALegacy      PublicKeyAlgorithm = 22
	PubKeyX25519           PublicKeyAlgorithm = 25
	PubKeyX448             PublicKeyAlgorithm = 26
	PubKeyEd25519          PublicKeyAlgorithm = 27
	PubKeyEd448            PublicKeyAlgorithm = 28
)

// HashAlgorithm is the OpenPGP hash algorithm identifier.
type HashAlgorithm uint8

const (
	HashMD5      HashAlgorithm = 1
	HashSHA1     HashAlgorithm = 2
	HashRIPEMD   HashAlgorithm = 3
	HashSHA256   HashAlgorithm = 8
	HashSHA384   HashAlgorithm = 9
	HashSHA512   HashAlgorithm = 10
	HashSHA224   HashAlgorithm = 11
	HashSHA3_256 HashAlgorithm = 12
	HashSHA3_512 HashAlgorithm = 14
)

// Signature subpacket types defined by RFC 4880 and RFC 9580.
const (
	SubpacketSignatureCreationTime   uint8 = 2
	SubpacketSignatureExpirationTime uint8 = 3
	SubpacketKeyExpirationTime       uint8 = 9
	SubpacketIssuer                  uint8 = 16
	SubpacketPrimaryUserID           uint8 = 25
	SubpacketKeyFlags                uint8 = 27
	SubpacketRevocationReason        uint8 = 29
	SubpacketEmbeddedSignature       uint8 = 32
	SubpacketIssuerFingerprint       uint8 = 33
)

// KeyFlags is the low eight bits of the OpenPGP Key Flags subpacket.
type KeyFlags uint8

const (
	KeyFlagCertify        KeyFlags = 0x01
	KeyFlagSign           KeyFlags = 0x02
	KeyFlagEncryptComms   KeyFlags = 0x04
	KeyFlagEncryptStorage KeyFlags = 0x08
	KeyFlagSplit          KeyFlags = 0x10
	KeyFlagAuthentication KeyFlags = 0x20
	KeyFlagShared         KeyFlags = 0x80
)

func (f KeyFlags) CanSign() bool { return f&KeyFlagSign != 0 }

// Subpacket is a decoded signature subpacket. The critical bit is separated
// from Type.
type Subpacket struct {
	Type     uint8
	Critical bool
	Data     []byte
}

// IssuerFingerprint is parsed only from a hashed Issuer Fingerprint
// subpacket.
type IssuerFingerprint struct {
	Version     uint8
	Fingerprint []byte
}

// RevocationReason is parsed only from a hashed Revocation Reason subpacket.
type RevocationReason struct {
	Code   uint8
	Reason string
}

// MPI is an OpenPGP multiprecision integer.
type MPI struct {
	Bits  uint16
	Bytes []byte
}

// Signature is a structurally parsed v4 or v6 OpenPGP signature.
//
// Trust-bearing fields are populated exclusively from HashedSubpackets.
// UnhashedTrustFields records forbidden trust fields found in the unhashed
// area; TrustValid rejects such signatures. This preserves forensic
// visibility without ever allowing unauthenticated data to affect trust.
type Signature struct {
	Version             uint8
	Type                SignatureType
	PublicKeyAlg        PublicKeyAlgorithm
	HashAlg             HashAlgorithm
	HashPrefix          [2]byte
	Salt                []byte
	SignatureMPIs       []MPI
	RawSignature        []byte
	HashedSubpackets    []Subpacket
	UnhashedSubpackets  []Subpacket
	UnhashedTrustFields []uint8

	CreationTime        *time.Time
	SignatureExpiration uint32
	KeyExpiration       uint32
	KeyFlags            KeyFlags
	KeyFlagsSet         bool
	IssuerFingerprint   *IssuerFingerprint
	RevocationReason    *RevocationReason
	PrimaryUserID       *bool
	EmbeddedSignatures  []Signature

	hashedHeader []byte
}

// ParseSignaturePacket parses a Packet with Tag 2.
func ParseSignaturePacket(p Packet) (*Signature, error) {
	if p.Tag != TagSignature {
		return nil, fmt.Errorf("%w: got tag %d", ErrInvalidSignature, p.Tag)
	}
	return ParseSignature(p.Body)
}

// ParseSignature parses a v4 or v6 Signature packet body. It parses both
// subpacket areas but trusts only the hashed area.
func ParseSignature(body []byte) (*Signature, error) {
	return parseSignature(body, 0)
}

// ParseSignatureStrict parses a signature and immediately rejects unhashed
// trust fields. ParseSignature remains useful for forensic inspection because
// it exposes those violations without applying them to trust fields.
func ParseSignatureStrict(body []byte) (*Signature, error) {
	s, err := ParseSignature(body)
	if err != nil {
		return nil, err
	}
	if err := s.TrustValid(); err != nil {
		return nil, err
	}
	return s, nil
}

const maxEmbeddedSignatureDepth = 4

func parseSignature(body []byte, embeddedDepth int) (*Signature, error) {
	if len(body) < 6 {
		return nil, fmt.Errorf("%w: too short", ErrInvalidSignature)
	}
	version := body[0]
	if version != 4 && version != 6 {
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedSignatureVersion, version)
	}

	s := &Signature{
		Version:      version,
		Type:         SignatureType(body[1]),
		PublicKeyAlg: PublicKeyAlgorithm(body[2]),
		HashAlg:      HashAlgorithm(body[3]),
	}
	off := 4
	var hashedLen, unhashedLen uint64
	if version == 4 {
		if len(body) < off+2 {
			return nil, fmt.Errorf("%w: missing hashed length", ErrInvalidSignature)
		}
		hashedLen = uint64(binary.BigEndian.Uint16(body[off : off+2]))
		off += 2
	} else {
		if len(body) < off+4 {
			return nil, fmt.Errorf("%w: missing hashed length", ErrInvalidSignature)
		}
		hashedLen = uint64(binary.BigEndian.Uint32(body[off : off+4]))
		off += 4
	}
	if hashedLen > uint64(len(body)-off) {
		return nil, fmt.Errorf("%w: hashed subpackets truncated", ErrTruncated)
	}
	hashedEnd := off + int(hashedLen)
	s.hashedHeader = body[:hashedEnd]
	var err error
	s.HashedSubpackets, err = parseSubpackets(body[off:hashedEnd])
	if err != nil {
		return nil, err
	}
	off = hashedEnd

	if version == 4 {
		if len(body) < off+2 {
			return nil, fmt.Errorf("%w: missing unhashed length", ErrTruncated)
		}
		unhashedLen = uint64(binary.BigEndian.Uint16(body[off : off+2]))
		off += 2
	} else {
		if len(body) < off+4 {
			return nil, fmt.Errorf("%w: missing unhashed length", ErrTruncated)
		}
		unhashedLen = uint64(binary.BigEndian.Uint32(body[off : off+4]))
		off += 4
	}
	if unhashedLen > uint64(len(body)-off) {
		return nil, fmt.Errorf("%w: unhashed subpackets truncated", ErrTruncated)
	}
	unhashedEnd := off + int(unhashedLen)
	s.UnhashedSubpackets, err = parseSubpackets(body[off:unhashedEnd])
	if err != nil {
		return nil, err
	}
	off = unhashedEnd

	if len(body) < off+2 {
		return nil, fmt.Errorf("%w: missing hash prefix", ErrTruncated)
	}
	copy(s.HashPrefix[:], body[off:off+2])
	off += 2
	if version == 6 {
		if len(body) < off+1 {
			return nil, fmt.Errorf("%w: missing salt length", ErrTruncated)
		}
		saltLen := int(body[off])
		off++
		if len(body) < off+saltLen {
			return nil, fmt.Errorf("%w: salt truncated", ErrTruncated)
		}
		s.Salt = append([]byte(nil), body[off:off+saltLen]...)
		off += saltLen
	}

	material := body[off:]
	if err := s.parseSignatureMaterial(material); err != nil {
		return nil, err
	}
	if err := s.parseHashedTrustFields(embeddedDepth); err != nil {
		return nil, err
	}
	s.recordUnhashedTrustFields()
	return s, nil
}

func parseSubpackets(data []byte) ([]Subpacket, error) {
	var out []Subpacket
	for off := 0; off < len(data); {
		n, used, err := parseSubpacketLength(data[off:])
		if err != nil {
			return nil, err
		}
		off += used
		if n == 0 {
			return nil, fmt.Errorf("%w: zero-length subpacket", ErrInvalidSignature)
		}
		if n > uint64(len(data)-off) {
			return nil, fmt.Errorf("%w: subpacket truncated", ErrTruncated)
		}
		typeOctet := data[off]
		sp := Subpacket{
			Type:     typeOctet & 0x7f,
			Critical: typeOctet&0x80 != 0,
		}
		if n > 1 {
			sp.Data = append([]byte(nil), data[off+1:off+int(n)]...)
		} else {
			sp.Data = []byte{}
		}
		if sp.Critical && !knownSubpacketType(sp.Type) {
			return nil, fmt.Errorf("%w: type %d", ErrUnknownCriticalSubpacket, sp.Type)
		}
		out = append(out, sp)
		off += int(n)
	}
	return out, nil
}

func parseSubpacketLength(data []byte) (uint64, int, error) {
	if len(data) == 0 {
		return 0, 0, fmt.Errorf("%w: missing subpacket length", ErrTruncated)
	}
	first := data[0]
	switch {
	case first < 192:
		return uint64(first), 1, nil
	case first < 255:
		if len(data) < 2 {
			return 0, 0, fmt.Errorf("%w: subpacket length truncated", ErrTruncated)
		}
		return uint64(first-192)<<8 + uint64(data[1]) + 192, 2, nil
	default:
		if len(data) < 5 {
			return 0, 0, fmt.Errorf("%w: subpacket length truncated", ErrTruncated)
		}
		return uint64(binary.BigEndian.Uint32(data[1:5])), 5, nil
	}
}

func knownSubpacketType(t uint8) bool {
	switch t {
	case 2, 3, 4, 5, 6, 7, 9, 11, 12, 16, 21, 22, 23, 24, 25, 26, 27,
		28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39:
		return true
	default:
		// Types 0, 1, 8, 10, 13-15, 17-20 are reserved or unassigned.
		return false
	}
}

func (s *Signature) parseHashedTrustFields(embeddedDepth int) error {
	seen := make(map[uint8]struct{})
	for _, sp := range s.HashedSubpackets {
		if !isTrustSubpacket(sp.Type) {
			continue
		}
		if _, ok := seen[sp.Type]; ok {
			return fmt.Errorf("%w: type %d in hashed area", ErrDuplicateSubpacket, sp.Type)
		}
		seen[sp.Type] = struct{}{}
		switch sp.Type {
		case SubpacketSignatureCreationTime:
			if len(sp.Data) != 4 {
				return fmt.Errorf("%w: creation time length %d", ErrInvalidSignature, len(sp.Data))
			}
			t := time.Unix(int64(binary.BigEndian.Uint32(sp.Data)), 0).UTC()
			s.CreationTime = &t
		case SubpacketSignatureExpirationTime:
			if len(sp.Data) != 4 {
				return fmt.Errorf("%w: signature expiration length %d", ErrInvalidSignature, len(sp.Data))
			}
			s.SignatureExpiration = binary.BigEndian.Uint32(sp.Data)
		case SubpacketKeyExpirationTime:
			if len(sp.Data) != 4 {
				return fmt.Errorf("%w: key expiration length %d", ErrInvalidSignature, len(sp.Data))
			}
			s.KeyExpiration = binary.BigEndian.Uint32(sp.Data)
		case SubpacketKeyFlags:
			if len(sp.Data) == 0 {
				return fmt.Errorf("%w: empty key flags", ErrInvalidSignature)
			}
			s.KeyFlags = KeyFlags(sp.Data[0])
			s.KeyFlagsSet = true
		case SubpacketIssuerFingerprint:
			issuer, err := parseIssuerFingerprint(sp.Data)
			if err != nil {
				return err
			}
			s.IssuerFingerprint = issuer
		case SubpacketRevocationReason:
			if len(sp.Data) < 1 {
				return fmt.Errorf("%w: empty revocation reason", ErrInvalidSignature)
			}
			reason := &RevocationReason{Code: sp.Data[0], Reason: string(sp.Data[1:])}
			s.RevocationReason = reason
		case SubpacketPrimaryUserID:
			if len(sp.Data) != 1 {
				return fmt.Errorf("%w: primary user ID length %d", ErrInvalidSignature, len(sp.Data))
			}
			v := sp.Data[0] != 0
			s.PrimaryUserID = &v
		case SubpacketEmbeddedSignature:
			if embeddedDepth >= maxEmbeddedSignatureDepth {
				return fmt.Errorf("%w: embedded signature nesting limit", ErrInvalidSignature)
			}
			embedded, err := parseSignature(sp.Data, embeddedDepth+1)
			if err != nil {
				return fmt.Errorf("%w: embedded signature: %v", ErrInvalidSignature, err)
			}
			s.EmbeddedSignatures = append(s.EmbeddedSignatures, *embedded)
		}
	}
	return nil
}

func parseIssuerFingerprint(data []byte) (*IssuerFingerprint, error) {
	if len(data) < 2 {
		return nil, fmt.Errorf("%w: issuer fingerprint too short", ErrInvalidSignature)
	}
	version := data[0]
	fp := append([]byte(nil), data[1:]...)
	switch version {
	case 4:
		if len(fp) != 20 {
			return nil, fmt.Errorf("%w: v4 issuer fingerprint length %d", ErrInvalidSignature, len(fp))
		}
	case 5, 6:
		if len(fp) != 32 {
			return nil, fmt.Errorf("%w: v%d issuer fingerprint length %d", ErrInvalidSignature, version, len(fp))
		}
	default:
		return nil, fmt.Errorf("%w: issuer fingerprint version %d", ErrInvalidSignature, version)
	}
	return &IssuerFingerprint{Version: version, Fingerprint: fp}, nil
}

func (s *Signature) recordUnhashedTrustFields() {
	seen := make(map[uint8]struct{})
	for _, sp := range s.UnhashedSubpackets {
		if !isTrustSubpacket(sp.Type) {
			continue
		}
		if _, ok := seen[sp.Type]; ok {
			continue
		}
		seen[sp.Type] = struct{}{}
		s.UnhashedTrustFields = append(s.UnhashedTrustFields, sp.Type)
	}
}

func isTrustSubpacket(t uint8) bool {
	switch t {
	case SubpacketSignatureCreationTime,
		SubpacketSignatureExpirationTime,
		SubpacketKeyExpirationTime,
		SubpacketKeyFlags,
		SubpacketIssuerFingerprint,
		SubpacketRevocationReason,
		SubpacketPrimaryUserID,
		SubpacketEmbeddedSignature:
		return true
	default:
		return false
	}
}

// TrustValid rejects signatures that place trust-affecting subpackets in the
// unauthenticated unhashed area. It also enforces the required hashed issuer
// fingerprint for v6 signatures.
func (s *Signature) TrustValid() error {
	if s == nil {
		return ErrInvalidSignature
	}
	if len(s.UnhashedTrustFields) != 0 {
		return fmt.Errorf("%w: types %v", ErrUnhashedTrustField, s.UnhashedTrustFields)
	}
	if s.Version == 6 && s.IssuerFingerprint == nil {
		return ErrIssuerNotHashed
	}
	return nil
}

func (s *Signature) parseSignatureMaterial(material []byte) error {
	switch s.PublicKeyAlg {
	case PubKeyRSAEncryptOrSign, PubKeyRSAEncryptOnly, PubKeyRSASignOnly:
		mpi, rest, err := readMPI(material)
		if err != nil {
			return err
		}
		if len(rest) != 0 {
			return fmt.Errorf("%w: trailing RSA signature data", ErrInvalidSignature)
		}
		s.SignatureMPIs = []MPI{mpi}
	case PubKeyDSA, PubKeyECDSA, PubKeyEdDSALegacy:
		r, rest, err := readMPI(material)
		if err != nil {
			return err
		}
		sv, rest2, err := readMPI(rest)
		if err != nil {
			return err
		}
		if len(rest2) != 0 {
			return fmt.Errorf("%w: trailing signature data", ErrInvalidSignature)
		}
		s.SignatureMPIs = []MPI{r, sv}
	case PubKeyEd25519:
		if len(material) != ed25519.SignatureSize {
			return fmt.Errorf("%w: Ed25519 signature length %d", ErrInvalidSignature, len(material))
		}
		s.RawSignature = append([]byte(nil), material...)
	case PubKeyEd448:
		if len(material) != 114 {
			return fmt.Errorf("%w: Ed448 signature length %d", ErrInvalidSignature, len(material))
		}
		s.RawSignature = append([]byte(nil), material...)
	default:
		s.RawSignature = append([]byte(nil), material...)
	}
	return nil
}

func readMPI(data []byte) (MPI, []byte, error) {
	if len(data) < 2 {
		return MPI{}, nil, fmt.Errorf("%w: MPI length truncated", ErrInvalidSignature)
	}
	bits := binary.BigEndian.Uint16(data[:2])
	n := (int(bits) + 7) / 8
	if len(data) < 2+n {
		return MPI{}, nil, fmt.Errorf("%w: MPI body truncated", ErrTruncated)
	}
	m := MPI{
		Bits:  bits,
		Bytes: append([]byte(nil), data[2:2+n]...),
	}
	return m, data[2+n:], nil
}

// Verify checks the signature over signedData using key. It verifies the
// hashed issuer fingerprint when present and always rejects unhashed trust
// fields before touching the cryptographic material.
func (s *Signature) Verify(signedData []byte, key *PublicKey) error {
	if err := s.TrustValid(); err != nil {
		return err
	}
	if key == nil {
		return ErrInvalidPublicKey
	}
	if s.IssuerFingerprint != nil {
		if s.IssuerFingerprint.Version != key.Version ||
			!bytes.Equal(s.IssuerFingerprint.Fingerprint, key.Fingerprint) {
			return ErrIssuerMismatch
		}
	}
	digest, hashID, err := s.digest(signedData)
	if err != nil {
		return err
	}
	if subtle.ConstantTimeCompare(digest[:2], s.HashPrefix[:]) != 1 {
		return ErrSignatureMismatch
	}

	switch s.PublicKeyAlg {
	case PubKeyRSAEncryptOrSign, PubKeyRSAEncryptOnly, PubKeyRSASignOnly:
		rsaKey := key.RSAKey()
		if rsaKey == nil {
			return ErrUnsupportedPublicKeyAlgorithm
		}
		if len(s.SignatureMPIs) != 1 {
			return ErrInvalidSignature
		}
		sig := leftPad(s.SignatureMPIs[0].Bytes, rsaKey.Size())
		if err := rsa.VerifyPKCS1v15(rsaKey, hashID, digest, sig); err != nil {
			return fmt.Errorf("%w: %v", ErrSignatureMismatch, err)
		}
	case PubKeyDSA:
		if key.DSA == nil || len(s.SignatureMPIs) != 2 {
			return ErrUnsupportedPublicKeyAlgorithm
		}
		r := new(big.Int).SetBytes(s.SignatureMPIs[0].Bytes)
		sv := new(big.Int).SetBytes(s.SignatureMPIs[1].Bytes)
		if !dsa.Verify(key.DSA, digest, r, sv) {
			return ErrSignatureMismatch
		}
	case PubKeyECDSA:
		if key.ECDSA == nil || len(s.SignatureMPIs) != 2 {
			return ErrUnsupportedPublicKeyAlgorithm
		}
		r := new(big.Int).SetBytes(s.SignatureMPIs[0].Bytes)
		sv := new(big.Int).SetBytes(s.SignatureMPIs[1].Bytes)
		if !ecdsa.Verify(key.ECDSA, digest, r, sv) {
			return ErrSignatureMismatch
		}
	case PubKeyEd25519:
		if len(key.Ed25519) != ed25519.PublicKeySize || len(s.RawSignature) != ed25519.SignatureSize {
			return ErrUnsupportedPublicKeyAlgorithm
		}
		if !ed25519.Verify(ed25519.PublicKey(key.Ed25519), digest, s.RawSignature) {
			return ErrSignatureMismatch
		}
	case PubKeyEdDSALegacy:
		if key.Ed25519 == nil || len(s.SignatureMPIs) != 2 {
			return ErrUnsupportedPublicKeyAlgorithm
		}
		sig := make([]byte, ed25519.SignatureSize)
		copy(sig[:32], mpiToNativeLE32(s.SignatureMPIs[0]))
		copy(sig[32:], mpiToNativeLE32(s.SignatureMPIs[1]))
		if !ed25519.Verify(ed25519.PublicKey(key.Ed25519), digest, sig) {
			return ErrSignatureMismatch
		}
	default:
		return ErrUnsupportedPublicKeyAlgorithm
	}
	return nil
}

func (s *Signature) digest(signedData []byte) ([]byte, crypto.Hash, error) {
	h, hashID, err := newHash(s.HashAlg)
	if err != nil {
		return nil, 0, err
	}
	if s.Version == 4 {
		h.Write(signedData)
		h.Write(s.hashedHeader)
		h.Write([]byte{4, 0xff})
		var lenBuf [4]byte
		binary.BigEndian.PutUint32(lenBuf[:], uint32(len(s.hashedHeader)))
		h.Write(lenBuf[:])
	} else {
		// V6 signatures hash the salt before all other data.
		h.Write(s.Salt)
		h.Write(signedData)
		h.Write(s.hashedHeader)
		h.Write([]byte{6, 0xff})
		var lenBuf [4]byte
		binary.BigEndian.PutUint32(lenBuf[:], uint32(len(s.hashedHeader)+len(s.Salt)))
		h.Write(lenBuf[:])
	}
	return h.Sum(nil), hashID, nil
}

func newHash(alg HashAlgorithm) (hash.Hash, crypto.Hash, error) {
	switch alg {
	case HashSHA1:
		return sha1.New(), crypto.SHA1, nil
	case HashSHA224:
		return sha256.New224(), crypto.SHA224, nil
	case HashSHA256:
		return sha256.New(), crypto.SHA256, nil
	case HashSHA384:
		return sha512.New384(), crypto.SHA384, nil
	case HashSHA512:
		return sha512.New(), crypto.SHA512, nil
	default:
		return nil, 0, fmt.Errorf("%w: %d", ErrUnsupportedHash, alg)
	}
}

func leftPad(b []byte, size int) []byte {
	if len(b) >= size {
		return b[len(b)-size:]
	}
	out := make([]byte, size)
	copy(out[size-len(b):], b)
	return out
}

func mpiToNativeLE32(m MPI) []byte {
	out := make([]byte, 32)
	be := leftPad(m.Bytes, 32)
	for i := 0; i < 32; i++ {
		out[i] = be[31-i]
	}
	return out
}
