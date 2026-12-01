package certverify

import (
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rsa"
	"fmt"
	"math/big"
)

// CertificateType is the numeric OpenSSH certificate type field.
type CertificateType uint32

const (
	CertificateTypeUser CertificateType = 1
	CertificateTypeHost CertificateType = 2
)

const (
	CertTypeEd25519 = "ssh-ed25519-cert-v01@openssh.com"
	CertTypeECDSA   = "ecdsa-sha2-nistp256-cert-v01@openssh.com"
	CertTypeRSA     = "ssh-rsa-cert-v01@openssh.com"
	// CertTypeRSASHA256 is accepted as an RSA certificate spelling used by
	// some provisioning systems. The public-key fields are identical to
	// CertTypeRSA.
	CertTypeRSASHA256 = "rsa-sha2-256-cert-v01@openssh.com"
)

const (
	KeyTypeEd25519 = "ssh-ed25519"
	KeyTypeECDSA   = "ecdsa-sha2-nistp256"
	KeyTypeRSA     = "ssh-rsa"
)

func (t CertificateType) String() string {
	switch t {
	case CertificateTypeUser:
		return "user"
	case CertificateTypeHost:
		return "host"
	default:
		return fmt.Sprintf("unknown(%d)", uint32(t))
	}
}

// Certificate is the fully parsed contents of an OpenSSH v01 certificate.
type Certificate struct {
	// CertificateType is the certificate type string from the wire format.
	CertificateType string
	Nonce           []byte

	KeyType   string
	PublicKey any

	Serial uint64
	// Type is 1 for a user certificate and 2 for a host certificate.
	Type  CertificateType
	KeyID string

	ValidPrincipals []string
	ValidAfter      uint64
	ValidBefore     uint64

	CriticalOptions map[string]string
	Extensions      map[string]string
	Reserved        []byte

	SignatureKeyType string
	SignatureKey     any

	SignatureAlgorithm string
	Signature          []byte

	// SignedData is the exact byte range covered by the CA signature: from
	// the certificate type through the signature_key field, inclusive.
	SignedData []byte

	raw []byte
}

func (c *Certificate) IsUser() bool {
	return c != nil && c.Type == CertificateTypeUser
}

func (c *Certificate) IsHost() bool {
	return c != nil && c.Type == CertificateTypeHost
}

type certKeyKind uint8

const (
	certKeyEd25519 certKeyKind = iota + 1
	certKeyECDSA
	certKeyRSA
)

// ParseCertificate strictly parses an OpenSSH certificate wire blob. The
// input is copied before parsing so the returned certificate is independent
// from caller mutation.
func ParseCertificate(data []byte) (*Certificate, error) {
	if len(data) == 0 {
		return nil, fmt.Errorf("%w: empty certificate", ErrMalformedCertificate)
	}

	raw := append([]byte(nil), data...)
	r := &wireReader{data: raw}

	certTypeBytes, err := r.readString()
	if err != nil {
		return nil, err
	}
	certType := string(certTypeBytes)
	kind, err := certKindForType(certType)
	if err != nil {
		return nil, err
	}

	nonce, err := r.readString()
	if err != nil {
		return nil, err
	}

	keyType, publicKey, err := parseSubjectKey(kind, r)
	if err != nil {
		return nil, err
	}

	serial, err := r.readUint64()
	if err != nil {
		return nil, err
	}

	certTypeNumber, err := r.readUint32()
	if err != nil {
		return nil, err
	}
	typ := CertificateType(certTypeNumber)
	if typ != CertificateTypeUser && typ != CertificateTypeHost {
		return nil, fmt.Errorf("%w: unknown certificate purpose %d", ErrMalformedCertificate, certTypeNumber)
	}

	keyIDBytes, err := r.readString()
	if err != nil {
		return nil, err
	}
	keyID := string(keyIDBytes)

	principalsBytes, err := r.readString()
	if err != nil {
		return nil, err
	}
	principals, err := parsePrincipals(principalsBytes)
	if err != nil {
		return nil, err
	}

	validAfter, err := r.readUint64()
	if err != nil {
		return nil, err
	}
	validBefore, err := r.readUint64()
	if err != nil {
		return nil, err
	}

	criticalBytes, err := r.readString()
	if err != nil {
		return nil, err
	}
	criticalOptions, err := parseOptions(criticalBytes, "critical option")
	if err != nil {
		return nil, err
	}

	extensionsBytes, err := r.readString()
	if err != nil {
		return nil, err
	}
	extensions, err := parseOptions(extensionsBytes, "extension")
	if err != nil {
		return nil, err
	}

	reservedBytes, err := r.readString()
	if err != nil {
		return nil, err
	}
	if len(reservedBytes) != 0 {
		return nil, fmt.Errorf("%w: reserved field must be empty", ErrMalformedCertificate)
	}

	signatureKeyBytes, err := r.readString()
	if err != nil {
		return nil, err
	}
	signatureKeyType, signatureKey, err := parsePublicKeyBlob(signatureKeyBytes)
	if err != nil {
		return nil, fmt.Errorf("parse CA key: %w", err)
	}

	signedEnd := r.off
	signatureBlob, err := r.readString()
	if err != nil {
		return nil, err
	}
	if err := r.done(); err != nil {
		return nil, err
	}

	signatureAlgorithm, signature, err := parseSignatureBlob(signatureBlob)
	if err != nil {
		return nil, err
	}

	return &Certificate{
		CertificateType:    certType,
		Nonce:              nonce,
		KeyType:            keyType,
		PublicKey:          publicKey,
		Serial:             serial,
		Type:               typ,
		KeyID:              keyID,
		ValidPrincipals:    principals,
		ValidAfter:         validAfter,
		ValidBefore:        validBefore,
		CriticalOptions:    criticalOptions,
		Extensions:         extensions,
		Reserved:           reservedBytes,
		SignatureKeyType:   signatureKeyType,
		SignatureKey:       signatureKey,
		SignatureAlgorithm: signatureAlgorithm,
		Signature:          signature,
		SignedData:         raw[:signedEnd],
		raw:                raw,
	}, nil
}

// ParseCertificateBytes is an alias for ParseCertificate.
func ParseCertificateBytes(data []byte) (*Certificate, error) {
	return ParseCertificate(data)
}

// Parse is an alias for ParseCertificate.
func Parse(data []byte) (*Certificate, error) {
	return ParseCertificate(data)
}

func certKindForType(certType string) (certKeyKind, error) {
	switch certType {
	case CertTypeEd25519:
		return certKeyEd25519, nil
	case CertTypeECDSA:
		return certKeyECDSA, nil
	case CertTypeRSA, CertTypeRSASHA256:
		return certKeyRSA, nil
	default:
		return 0, fmt.Errorf("%w: %q", ErrUnsupportedCertificateType, certType)
	}
}

func parseSubjectKey(kind certKeyKind, r *wireReader) (string, any, error) {
	switch kind {
	case certKeyEd25519:
		raw, err := r.readString()
		if err != nil {
			return "", nil, err
		}
		if len(raw) != ed25519.PublicKeySize {
			return "", nil, fmt.Errorf("%w: Ed25519 public key has length %d", ErrMalformedCertificate, len(raw))
		}
		return KeyTypeEd25519, ed25519.PublicKey(append([]byte(nil), raw...)), nil

	case certKeyECDSA:
		curve, point, err := parseECDSAParameters(r)
		if err != nil {
			return "", nil, err
		}
		if curve != "nistp256" {
			return "", nil, fmt.Errorf("%w: unsupported ECDSA curve %q", ErrUnsupportedKeyType, curve)
		}
		key, err := ecdsaPublicKey(point)
		if err != nil {
			return "", nil, err
		}
		return KeyTypeECDSA, key, nil

	case certKeyRSA:
		key, err := parseRSAParameters(r)
		if err != nil {
			return "", nil, err
		}
		return KeyTypeRSA, key, nil
	default:
		return "", nil, fmt.Errorf("%w: certificate key kind", ErrUnsupportedKeyType)
	}
}

func parsePublicKeyBlob(blob []byte) (string, any, error) {
	r := &wireReader{data: blob}
	keyTypeBytes, err := r.readString()
	if err != nil {
		return "", nil, err
	}
	keyType := string(keyTypeBytes)

	switch keyType {
	case KeyTypeEd25519:
		raw, err := r.readString()
		if err != nil {
			return "", nil, err
		}
		if len(raw) != ed25519.PublicKeySize {
			return "", nil, fmt.Errorf("%w: Ed25519 public key has length %d", ErrMalformedCertificate, len(raw))
		}
		if err := r.done(); err != nil {
			return "", nil, err
		}
		return keyType, ed25519.PublicKey(append([]byte(nil), raw...)), nil

	case KeyTypeECDSA:
		curve, point, err := parseECDSAParameters(r)
		if err != nil {
			return "", nil, err
		}
		if curve != "nistp256" {
			return "", nil, fmt.Errorf("%w: unsupported ECDSA curve %q", ErrUnsupportedKeyType, curve)
		}
		key, err := ecdsaPublicKey(point)
		if err != nil {
			return "", nil, err
		}
		if err := r.done(); err != nil {
			return "", nil, err
		}
		return keyType, key, nil

	case KeyTypeRSA, "rsa-sha2-256", "rsa-sha2-512":
		key, err := parseRSAParameters(r)
		if err != nil {
			return "", nil, err
		}
		if err := r.done(); err != nil {
			return "", nil, err
		}
		return keyType, key, nil

	default:
		return "", nil, fmt.Errorf("%w: %q", ErrUnsupportedKeyType, keyType)
	}
}

func parseECDSAParameters(r *wireReader) (string, []byte, error) {
	curveBytes, err := r.readString()
	if err != nil {
		return "", nil, err
	}
	point, err := r.readString()
	if err != nil {
		return "", nil, err
	}
	return string(curveBytes), point, nil
}

func ecdsaPublicKey(point []byte) (*ecdsa.PublicKey, error) {
	if len(point) != 65 || point[0] != 4 {
		return nil, fmt.Errorf("%w: malformed nistp256 public point", ErrMalformedCertificate)
	}

	curve := elliptic.P256()
	x := new(big.Int).SetBytes(point[1:33])
	y := new(big.Int).SetBytes(point[33:65])
	if !curve.IsOnCurve(x, y) {
		return nil, fmt.Errorf("%w: nistp256 public point is not on the curve", ErrMalformedCertificate)
	}
	return &ecdsa.PublicKey{Curve: curve, X: x, Y: y}, nil
}

func parseRSAParameters(r *wireReader) (*rsa.PublicKey, error) {
	exponent, err := readMPInt(r, "RSA exponent")
	if err != nil {
		return nil, err
	}
	modulus, err := readMPInt(r, "RSA modulus")
	if err != nil {
		return nil, err
	}

	if exponent.Cmp(big.NewInt(3)) < 0 || exponent.Bit(0) == 0 {
		return nil, fmt.Errorf("%w: invalid RSA public exponent", ErrMalformedCertificate)
	}
	if exponent.BitLen() > 31 {
		return nil, fmt.Errorf("%w: RSA public exponent is too large", ErrMalformedCertificate)
	}
	if modulus.Sign() <= 0 || modulus.Bit(0) == 0 {
		return nil, fmt.Errorf("%w: invalid RSA modulus", ErrMalformedCertificate)
	}

	return &rsa.PublicKey{N: modulus, E: int(exponent.Int64())}, nil
}

func readMPInt(r *wireReader, field string) (*big.Int, error) {
	raw, err := r.readString()
	if err != nil {
		return nil, err
	}
	if len(raw) > 0 && raw[0]&0x80 != 0 {
		return nil, fmt.Errorf("%w: %s is negative", ErrMalformedCertificate, field)
	}
	value := new(big.Int).SetBytes(raw)
	if value.Sign() == 0 {
		return nil, fmt.Errorf("%w: %s is zero", ErrMalformedCertificate, field)
	}
	return value, nil
}

func parseSignatureBlob(blob []byte) (string, []byte, error) {
	r := &wireReader{data: blob}
	algorithmBytes, err := r.readString()
	if err != nil {
		return "", nil, err
	}
	algorithm := string(algorithmBytes)
	if algorithm == "" {
		return "", nil, fmt.Errorf("%w: empty signature algorithm", ErrMalformedCertificate)
	}
	signature, err := r.readString()
	if err != nil {
		return "", nil, err
	}
	if err := r.done(); err != nil {
		return "", nil, err
	}
	return algorithm, signature, nil
}

// parsePrincipals decodes the valid_principals field. Despite being one SSH
// string, its contents are zero or more principal strings packed together.
// An empty field is the OpenSSH wildcard form and is rejected later by the
// authorization policy.
func parsePrincipals(raw []byte) ([]string, error) {
	if len(raw) == 0 {
		return nil, nil
	}

	r := &wireReader{data: raw}
	principals := make([]string, 0, 1)
	for r.remaining() > 0 {
		principal, err := r.readString()
		if err != nil {
			return nil, err
		}
		principals = append(principals, string(principal))
	}
	if err := r.done(); err != nil {
		return nil, err
	}
	return principals, nil
}

func publicKeyEqual(a, b any) bool {
	switch ak := a.(type) {
	case ed25519.PublicKey:
		bk, ok := b.(ed25519.PublicKey)
		return ok && len(ak) == len(bk) && string(ak) == string(bk)
	case *ecdsa.PublicKey:
		bk, ok := b.(*ecdsa.PublicKey)
		return ok && ak != nil && bk != nil && ak.Curve != nil && bk.Curve != nil &&
			ak.X != nil && ak.Y != nil && bk.X != nil && bk.Y != nil &&
			ak.Curve.Params().Name == bk.Curve.Params().Name &&
			ak.X.Cmp(bk.X) == 0 && ak.Y.Cmp(bk.Y) == 0
	case *rsa.PublicKey:
		bk, ok := b.(*rsa.PublicKey)
		return ok && ak != nil && bk != nil && ak.N != nil && bk.N != nil &&
			ak.N.Cmp(bk.N) == 0 && ak.E == bk.E
	default:
		return false
	}
}
