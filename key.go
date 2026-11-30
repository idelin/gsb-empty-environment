package openpgp

import (
	"bytes"
	"crypto/ed25519"
	"crypto/sha1"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"time"
)

var ed25519CurveOID = []byte{0x2b, 0x06, 0x01, 0x04, 0x01, 0xda, 0x47, 0x0f, 0x01}

// PublicKey is a parsed v4 OpenPGP public key or public subkey.
type PublicKey struct {
	Version   uint8
	Created   time.Time
	Algorithm uint8
	IsSubkey  bool

	// Body is the complete packet body, exactly as parsed.
	Body []byte
	// Fingerprint is the RFC 4880 v4 SHA-1 fingerprint. OpenPGP v4 fingerprints
	// are defined as SHA-1 even though signature authentication itself is
	// restricted to SHA-256 and SHA-512 by this package.
	Fingerprint []byte
	KeyID       uint64
	// Ed25519 is populated for Ed25519 and legacy EdDSA Ed25519 keys.
	Ed25519 ed25519.PublicKey
}

// KeyIDHex returns the 64-bit OpenPGP key ID as lowercase hexadecimal.
func (k *PublicKey) KeyIDHex() string {
	return fmt.Sprintf("%016x", k.KeyID)
}

// FingerprintHex returns the key fingerprint as lowercase hexadecimal.
func (k *PublicKey) FingerprintHex() string {
	return hex.EncodeToString(k.Fingerprint)
}

// UserID is a User ID packet and the signatures attached to it.
type UserID struct {
	ID             []byte
	Certifications []*Signature
	Revocations    []*Signature
}

// Subkey is a public subkey together with its binding, cross-binding and
// revocation signatures.
type Subkey struct {
	Key             *PublicKey
	Bindings        []*Signature
	CrossSignatures []*Signature
	Revocations     []*Signature
}

// Certificate is one structurally parsed OpenPGP public-key certificate.
type Certificate struct {
	Primary          *PublicKey
	UserIDs          []*UserID
	Subkeys          []*Subkey
	DirectSignatures []*Signature
	Revocations      []*Signature
}

// ParseCertificate parses one public-key certificate consisting of a v4
// primary key, optional User IDs, v4 public subkeys, and their signatures.
//
// It only performs structural parsing. Call Validate (or a Verify method) to
// authenticate bindings, revocations, and expiry metadata.
func ParseCertificate(data []byte) (*Certificate, error) {
	packets, err := DecodePackets(data)
	if err != nil {
		return nil, err
	}
	if len(packets) == 0 {
		return nil, fmt.Errorf("%w: empty certificate", ErrMalformedPacket)
	}
	if packets[0].Header.Tag != TagPublicKey {
		return nil, fmt.Errorf("%w: certificate must begin with a public-key packet", ErrMalformedPacket)
	}

	primary, err := parsePublicKeyPacket(packets[0].Body, false)
	if err != nil {
		return nil, fmt.Errorf("primary key: %w", err)
	}
	cert := &Certificate{Primary: primary}

	var currentUID *UserID
	var currentSubkey *Subkey
	for i, packet := range packets[1:] {
		switch packet.Header.Tag {
		case TagPublicKey:
			return nil, fmt.Errorf("%w: multiple primary keys are not supported in one certificate", ErrUnsupportedPacket)

		case TagPublicSubkey:
			subkey, err := parsePublicKeyPacket(packet.Body, true)
			if err != nil {
				return nil, fmt.Errorf("subkey at packet %d: %w", i+1, err)
			}
			currentSubkey = &Subkey{Key: subkey}
			currentUID = nil
			cert.Subkeys = append(cert.Subkeys, currentSubkey)

		case TagUserID:
			currentUID = &UserID{ID: cloneBytes(packet.Body)}
			currentSubkey = nil
			cert.UserIDs = append(cert.UserIDs, currentUID)

		case TagSignature:
			sig, err := ParseSignatureBody(packet.Body)
			if err != nil {
				return nil, fmt.Errorf("signature packet %d: %w", i+1, err)
			}
			if err := attachCertificateSignature(cert, currentUID, currentSubkey, sig); err != nil {
				return nil, fmt.Errorf("signature packet %d: %w", i+1, err)
			}

		default:
			return nil, fmt.Errorf("%w: packet tag %d", ErrUnsupportedPacket, packet.Header.Tag)
		}
	}
	return cert, nil
}

func parsePublicKeyPacket(body []byte, isSubkey bool) (*PublicKey, error) {
	if len(body) < 6 {
		return nil, fmt.Errorf("%w: public-key body is too short", ErrTruncatedPacket)
	}
	if body[0] != 4 {
		return nil, fmt.Errorf("%w: only v4 keys are supported", ErrUnsupportedPacket)
	}

	key := &PublicKey{
		Version:   body[0],
		Created:   time.Unix(int64(binary.BigEndian.Uint32(body[1:5])), 0).UTC(),
		Algorithm: body[5],
		IsSubkey:  isSubkey,
		Body:      cloneBytes(body),
	}

	remaining := body[6:]
	switch key.Algorithm {
	case PubKeyAlgoEd25519:
		if len(remaining) != ed25519.PublicKeySize {
			return nil, fmt.Errorf("%w: Ed25519 key material has length %d", ErrMalformedPacket, len(remaining))
		}
		key.Ed25519 = cloneBytes(remaining)

	case PubKeyAlgoEdDSA:
		if len(remaining) < 1 {
			return nil, fmt.Errorf("%w: missing EdDSA curve OID", ErrTruncatedPacket)
		}
		oidLen := int(remaining[0])
		if oidLen > len(remaining)-1 {
			return nil, fmt.Errorf("%w: EdDSA curve OID overruns key body", ErrTruncatedPacket)
		}
		oid := remaining[1 : 1+oidLen]
		if !bytes.Equal(oid, ed25519CurveOID) {
			return nil, fmt.Errorf("%w: unsupported EdDSA curve OID %x", ErrUnsupportedPacket, oid)
		}
		point, err := parseEd25519Point(remaining[1+oidLen:])
		if err != nil {
			return nil, err
		}
		key.Ed25519 = point

	default:
		return nil, fmt.Errorf("%w: public-key algorithm %d", ErrUnsupportedPacket, key.Algorithm)
	}

	fingerprint := sha1.Sum(body)
	key.Fingerprint = cloneBytes(fingerprint[:])
	key.KeyID = binary.BigEndian.Uint64(fingerprint[len(fingerprint)-8:])
	return key, nil
}

func parseEd25519Point(data []byte) (ed25519.PublicKey, error) {
	point := cloneBytes(data)

	if len(point) == ed25519.PublicKeySize {
		return point, nil
	}
	if len(point) == ed25519.PublicKeySize+1 && point[0] == 0x40 {
		return point[1:], nil
	}
	if len(point) >= 2 {
		bits := int(binary.BigEndian.Uint16(point[:2]))
		n := (bits + 7) / 8
		if n == len(point)-2 {
			raw := point[2:]
			if len(raw) == ed25519.PublicKeySize {
				return cloneBytes(raw), nil
			}
			if len(raw) == ed25519.PublicKeySize+1 && raw[0] == 0x40 {
				return cloneBytes(raw[1:]), nil
			}
		}
	}
	return nil, fmt.Errorf("%w: invalid Ed25519 public point encoding", ErrMalformedPacket)
}

func attachCertificateSignature(cert *Certificate, uid *UserID, subkey *Subkey, sig *Signature) error {
	switch sig.Type {
	case SigTypeKeyRevocation:
		cert.Revocations = append(cert.Revocations, sig)

	case SigTypeSubkeyRevocation:
		if subkey == nil {
			return fmt.Errorf("%w: subkey revocation is not attached to a subkey", ErrMalformedPacket)
		}
		subkey.Revocations = append(subkey.Revocations, sig)

	case SigTypeSubkeyBinding:
		if subkey == nil {
			return fmt.Errorf("%w: subkey binding is not attached to a subkey", ErrMalformedPacket)
		}
		subkey.Bindings = append(subkey.Bindings, sig)

	case SigTypePrimaryBinding:
		if subkey == nil {
			return fmt.Errorf("%w: primary-key binding is not attached to a subkey", ErrMalformedPacket)
		}
		subkey.CrossSignatures = append(subkey.CrossSignatures, sig)

	case SigTypeDirectKey:
		cert.DirectSignatures = append(cert.DirectSignatures, sig)

	case SigTypeGenericCert, SigTypePersonaCert, SigTypeCasualCert, SigTypePositiveCert:
		if uid == nil {
			return fmt.Errorf("%w: certification is not attached to a User ID", ErrMalformedPacket)
		}
		uid.Certifications = append(uid.Certifications, sig)

	case SigTypeCertRevocation:
		if uid == nil {
			return fmt.Errorf("%w: certification revocation is not attached to a User ID", ErrMalformedPacket)
		}
		uid.Revocations = append(uid.Revocations, sig)

	default:
		return fmt.Errorf("%w in certificate: signature type %#x", ErrUnsupportedPacket, sig.Type)
	}
	return nil
}
