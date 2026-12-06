package gdoi

import (
	"fmt"
	"time"
)

// RFC 3547 SA KEK attribute values.
const (
	KEKAlgDES  uint16 = 1
	KEKAlg3DES uint16 = 2
	KEKAlgAES  uint16 = 3
)

const (
	SigHashSHA256 uint16 = 3
	SigHashSHA384 uint16 = 4
	SigHashSHA512 uint16 = 5
)

// Policy is the local minimum-security and anti-replay profile.
type Policy struct {
	// MinTEKKeyBits defaults to 256 when zero.
	MinTEKKeyBits int
	// MinIntegrityKeyBits defaults to 256 when zero.
	MinIntegrityKeyBits int
	// AllowedTransforms defaults to AES-CBC, AES-CTR, and AES-GCM-16.
	AllowedTransforms []uint8
	// AllowedAuthAlgorithms defaults to HMAC-SHA-256.
	AllowedAuthAlgorithms []uint16
	// MaxTEKLifetime limits a TEK lifetime when nonzero.
	MaxTEKLifetime time.Duration
	// ReplayWindow is the number of older unseen sequence values accepted for
	// multicast reordering. Zero means strictly increasing SEQ values.
	ReplayWindow uint32
	// SkipSymmetricIntegrity explicitly disables mandatory HASH/AEAD protection.
	// It exists for interoperability testing and should not be used in
	// production.
	SkipSymmetricIntegrity bool
	// RequirePullSignature requires a SIG payload in a pull response.
	RequirePullSignature bool
	// AllowUnprefixedSignatures accepts legacy signatures that omit the RFC
	// 6407 "rekey" domain separator. It is off by default.
	AllowUnprefixedSignatures bool
	// EnforceSAIDs compares populated SA KEK/TEK destination IDs with the group
	// ID. This is off by default because many GDOI profiles use opaque IDs.
	EnforceSAIDs bool
}

// DefaultPolicy returns the package's minimum security baseline.
func DefaultPolicy() Policy {
	return Policy{
		MinTEKKeyBits:         256,
		MinIntegrityKeyBits:   256,
		AllowedTransforms:     []uint8{TransformAESCBC, TransformAESCTR, TransformAESGCM16},
		AllowedAuthAlgorithms: []uint16{AuthHMACSHA256, AuthHMACSHA384, AuthHMACSHA512},
	}
}

func (p Policy) normalized() Policy {
	if p.MinTEKKeyBits <= 0 {
		p.MinTEKKeyBits = 256
	}
	if p.MinIntegrityKeyBits <= 0 {
		p.MinIntegrityKeyBits = 256
	}
	if len(p.AllowedTransforms) == 0 {
		p.AllowedTransforms = []uint8{TransformAESCBC, TransformAESCTR, TransformAESGCM16}
	}
	if len(p.AllowedAuthAlgorithms) == 0 {
		p.AllowedAuthAlgorithms = []uint16{AuthHMACSHA256, AuthHMACSHA384, AuthHMACSHA512}
	}
	return p
}

func containsTransform(allowed []uint8, v uint8) bool {
	for _, a := range allowed {
		if a == v {
			return true
		}
	}
	return false
}

func containsAuth(allowed []uint16, v uint16) bool {
	for _, a := range allowed {
		if a == v {
			return true
		}
	}
	return false
}

func isAEADTransform(t uint8) bool {
	switch t {
	case TransformAESCCM8, TransformAESCCM12, TransformAESCCM16,
		TransformAESGCM8, TransformAESGCM12, TransformAESGCM16:
		return true
	default:
		return false
	}
}

// TransformName returns a stable human-readable transform name.
func TransformName(t uint8) string {
	switch t {
	case TransformDES:
		return "DES"
	case Transform3DES:
		return "3DES"
	case TransformAESCBC:
		return "AES-CBC"
	case TransformAESCTR:
		return "AES-CTR"
	case TransformAESCCM8:
		return "AES-CCM-8"
	case TransformAESCCM12:
		return "AES-CCM-12"
	case TransformAESCCM16:
		return "AES-CCM-16"
	case TransformAESGCM8:
		return "AES-GCM-8"
	case TransformAESGCM12:
		return "AES-GCM-12"
	case TransformAESGCM16:
		return "AES-GCM-16"
	default:
		return fmt.Sprintf("TRANSFORM-%d", t)
	}
}

// AuthName returns a stable authentication algorithm name.
func AuthName(a uint16) string {
	switch a {
	case AuthHMACMD596:
		return "HMAC-MD5-96"
	case AuthHMACSHA196:
		return "HMAC-SHA1-96"
	case AuthHMACSHA256:
		return "HMAC-SHA-256"
	case AuthHMACSHA384:
		return "HMAC-SHA-384"
	case AuthHMACSHA512:
		return "HMAC-SHA-512"
	default:
		return fmt.Sprintf("AUTH-%d", a)
	}
}

// ValidateSATEK applies the local minimum-security profile to one SA TEK.
func (p Policy) ValidateSATEK(tek *SATEK, now time.Time) error {
	p = p.normalized()
	if tek == nil {
		return wrap(ErrPolicy, "missing SA TEK")
	}
	if tek.ProtocolID != ProtocolIPSECESP && tek.ProtocolID != ProtocolIPSECAH {
		return wrap(ErrUnsupported, "TEK protocol %d", tek.ProtocolID)
	}
	if tek.SPI == 0 {
		return wrap(ErrPolicy, "TEK SPI must be nonzero")
	}
	if !containsTransform(p.AllowedTransforms, tek.TransformID) {
		return wrap(ErrWeakSuite, "TEK transform %s is below the local baseline", TransformName(tek.TransformID))
	}
	if tek.KeyBits < p.MinTEKKeyBits {
		return wrap(ErrWeakSuite, "TEK key length %d is below minimum %d", tek.KeyBits, p.MinTEKKeyBits)
	}
	if !isAEADTransform(tek.TransformID) {
		if tek.AuthAlgorithm == 0 {
			return wrap(ErrWeakSuite, "TEK has no integrity algorithm")
		}
		if !containsAuth(p.AllowedAuthAlgorithms, tek.AuthAlgorithm) {
			return wrap(ErrWeakSuite, "TEK integrity algorithm %s is below baseline", AuthName(tek.AuthAlgorithm))
		}
	} else if tek.AuthAlgorithm != 0 && !containsAuth(p.AllowedAuthAlgorithms, tek.AuthAlgorithm) {
		return wrap(ErrWeakSuite, "TEK integrity algorithm %s is below baseline", AuthName(tek.AuthAlgorithm))
	}
	if lifeType, ok := tek.LifeType(); ok && lifeType != SALifeSeconds {
		return wrap(ErrInvalidLifetime, "TEK lifetime type %d is not seconds", lifeType)
	}
	if tek.LifetimeSeconds == 0 {
		return wrap(ErrInvalidLifetime, "TEK lifetime must be nonzero")
	}
	if p.MaxTEKLifetime > 0 && time.Duration(tek.LifetimeSeconds)*time.Second > p.MaxTEKLifetime {
		return wrap(ErrPolicy, "TEK lifetime exceeds local maximum")
	}
	if !tek.ValidFrom.IsZero() && now.Before(tek.ValidFrom) {
		return wrap(ErrExpiredKey, "TEK is not yet valid")
	}
	if !tek.ValidUntil.IsZero() && !now.Before(tek.ValidUntil) {
		return wrap(ErrExpiredKey, "TEK expired at %s", tek.ValidUntil.UTC().Format(time.RFC3339))
	}
	return nil
}

func (s *SAKEK) attrUint16(typ uint16) (uint16, bool) {
	for _, a := range s.Attributes {
		if a.Type == typ {
			return a.Uint16()
		}
	}
	return 0, false
}

func (s *SAKEK) attrUint32(typ uint16) (uint32, bool) {
	for _, a := range s.Attributes {
		if a.Type == typ {
			return a.Uint32()
		}
	}
	return 0, false
}

func (s *SAKEK) Algorithm() (uint16, bool)       { return s.attrUint16(2) }
func (s *SAKEK) KeyBits() (uint16, bool)         { return s.attrUint16(3) }
func (s *SAKEK) LifetimeSeconds() (uint32, bool) { return s.attrUint32(4) }
func (s *SAKEK) SigHash() (uint16, bool)         { return s.attrUint16(5) }
func (s *SAKEK) SigAlgorithm() (uint16, bool)    { return s.attrUint16(6) }

// ValidateSAKEK applies the rekey-KEK baseline.
func (p Policy) ValidateSAKEK(kek *SAKEK, now time.Time) error {
	p = p.normalized()
	if kek == nil {
		return wrap(ErrPolicy, "missing SA KEK")
	}
	if isZeroBytes(kek.SPI[:]) {
		return wrap(ErrPolicy, "KEK SPI must be nonzero")
	}
	if alg, ok := kek.Algorithm(); ok && alg != KEKAlgAES {
		return wrap(ErrWeakSuite, "KEK algorithm %d is not AES", alg)
	}
	if bits, ok := kek.KeyBits(); ok && int(bits) < p.MinTEKKeyBits {
		return wrap(ErrWeakSuite, "KEK key length %d is below minimum %d", bits, p.MinTEKKeyBits)
	}
	life, ok := kek.LifetimeSeconds()
	if !ok || life == 0 {
		return wrap(ErrInvalidLifetime, "KEK lifetime must be nonzero")
	}
	if hash, ok := kek.SigHash(); ok && hash != SigHashSHA256 {
		return wrap(ErrWeakSuite, "KEK signature hash %d is not SHA-256", hash)
	}
	if alg, ok := kek.SigAlgorithm(); ok && alg != uint16(SIGAlgECDSA256) && alg != uint16(SIGAlgECDSS) {
		return wrap(ErrWeakSuite, "KEK signature algorithm %d is not ECDSA-P256", alg)
	}
	return nil
}

func isZeroBytes(b []byte) bool {
	for _, v := range b {
		if v != 0 {
			return false
		}
	}
	return true
}

type stagedUpdate struct {
	TEKs []*InstalledTEK
	KEK  *KeyEncryptionKey
}

func stageKeys(group GroupID, sateks []*SATEK, sak *SAKEK, kd *KeyDownload, p Policy, now time.Time) (*stagedUpdate, error) {
	if kd == nil {
		return nil, wrap(ErrMalformed, "missing KD")
	}
	p = p.normalized()
	if len(kd.Packets) == 0 {
		return nil, wrap(ErrPolicy, "KD contains no key packets")
	}
	bySPI := make(map[uint32]*SATEK, len(sateks))
	for _, tek := range sateks {
		if tek == nil {
			return nil, wrap(ErrMalformed, "nil SA TEK")
		}
		tek.ParseSATEKAttributes()
		if _, exists := bySPI[tek.SPI]; exists {
			return nil, wrap(ErrSPIConflict, "duplicate SA TEK SPI %08x", tek.SPI)
		}
		bySPI[tek.SPI] = tek
	}
	kdBySPI := make(map[uint32]KeyPacket)
	var kekPacket *KeyPacket
	var seenKEK bool
	for i := range kd.Packets {
		pkt := kd.Packets[i]
		switch pkt.Type {
		case KDTypeTEK:
			if len(pkt.SPI) != 4 {
				return nil, wrap(ErrMalformed, "TEK key packet SPI length %d", len(pkt.SPI))
			}
			spi := uint32(pkt.SPI[0])<<24 | uint32(pkt.SPI[1])<<16 | uint32(pkt.SPI[2])<<8 | uint32(pkt.SPI[3])
			if _, exists := kdBySPI[spi]; exists {
				return nil, wrap(ErrSPIConflict, "duplicate KD SPI %08x", spi)
			}
			if _, ok := bySPI[spi]; !ok {
				return nil, wrap(ErrGroupMismatch, "KD SPI %08x has no matching SA TEK", spi)
			}
			kdBySPI[spi] = pkt
		case KDTypeKEK:
			if seenKEK {
				return nil, wrap(ErrPolicy, "multiple KEK key packets")
			}
			seenKEK = true
			cp := pkt
			kekPacket = &cp
		default:
			return nil, wrap(ErrUnsupported, "KD key packet type %d", pkt.Type)
		}
	}
	update := &stagedUpdate{}
	for spi, tek := range bySPI {
		pkt, ok := kdBySPI[spi]
		if !ok {
			return nil, wrap(ErrMalformed, "SA TEK SPI %08x has no key packet", spi)
		}
		if err := p.ValidateSATEK(tek, now); err != nil {
			return nil, err
		}
		encKey, ok := pkt.key(KeyAttrAlgorithm)
		if !ok || len(encKey) == 0 {
			return nil, wrap(ErrPolicy, "TEK %08x has no encryption key", spi)
		}
		wantBytes := (tek.KeyBits + 7) / 8
		if len(encKey) != wantBytes {
			return nil, wrap(ErrPolicy, "TEK %08x key is %d octets, want %d", spi, len(encKey), wantBytes)
		}
		var integrityKey []byte
		if !isAEADTransform(tek.TransformID) {
			integrityKey, ok = pkt.key(KeyAttrIntegrity)
			if !ok || len(integrityKey)*8 < p.MinIntegrityKeyBits {
				return nil, wrap(ErrWeakSuite, "TEK %08x integrity key missing or below %d bits", spi, p.MinIntegrityKeyBits)
			}
		} else if k, present := pkt.key(KeyAttrIntegrity); present {
			integrityKey = k
		}
		sourceAuthKey, _ := pkt.key(KeyAttrSourceAuth)
		it := &InstalledTEK{
			GroupID:       group,
			SPI:           spi,
			TransformID:   tek.TransformID,
			KeyBits:       tek.KeyBits,
			AuthAlgorithm: tek.AuthAlgorithm,
			Lifetime:      time.Duration(tek.LifetimeSeconds) * time.Second,
			EncryptionKey: append([]byte(nil), encKey...),
			IntegrityKey:  append([]byte(nil), integrityKey...),
			SourceAuthKey: append([]byte(nil), sourceAuthKey...),
		}
		if tek.ValidUntil.IsZero() {
			it.ExpiresAt = now.Add(it.Lifetime)
		} else {
			it.ExpiresAt = tek.ValidUntil
		}
		update.TEKs = append(update.TEKs, it)
	}
	if kekPacket != nil {
		if sak == nil {
			return nil, wrap(ErrGroupMismatch, "KEK key packet without SA KEK")
		}
		if err := p.ValidateSAKEK(sak, now); err != nil {
			return nil, err
		}
		if len(kekPacket.SPI) != 16 || !equalBytes(kekPacket.SPI, sak.SPI[:]) {
			return nil, wrap(ErrGroupMismatch, "KEK key packet SPI does not match SA KEK")
		}
		encKey, ok := kekPacket.key(KeyAttrAlgorithm)
		if !ok || len(encKey) == 0 {
			return nil, wrap(ErrPolicy, "KEK key packet has no encryption key")
		}
		// RFC 6407's KEK key packet carries KEK_ALGORITHM_KEY and
		// SIG_ALGORITHM_KEY. It has no symmetric integrity-key attribute;
		// HMAC-SHA-256 uses the KEK encryption key unless the host supplies a
		// separate integrity key out of band.
		integrityKey := []byte(nil)
		if len(encKey) != 32 {
			return nil, wrap(ErrWeakSuite, "KEK encryption key is %d octets, want 32", len(encKey))
		}
		kek := &KeyEncryptionKey{
			SPI:           append([]byte(nil), sak.SPI[:]...),
			EncryptionKey: append([]byte(nil), encKey...),
			IntegrityKey:  append([]byte(nil), integrityKey...),
		}
		if life, ok := sak.LifetimeSeconds(); ok {
			kek.Lifetime = time.Duration(life) * time.Second
			kek.ExpiresAt = now.Add(kek.Lifetime)
		}
		update.KEK = kek
	}
	return update, nil
}

func equalBytes(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
