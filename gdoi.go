// Package gdoi implements the wire formats, admission policy, and anti-replay
// state needed by a GDOI group member to consume RFC 6407 GROUPKEY-PULL
// responses and GROUPKEY-PUSH messages.
//
// The package deliberately depends only on the Go standard library.
package gdoi

import (
	"encoding/binary"
	"errors"
	"fmt"
	"time"
)

// GDOI payload types used by the GROUPKEY-PULL and GROUPKEY-PUSH exchanges.
// The generic payload header is four octets: Next Payload, RESERVED, and a
// two-octet Payload Length.
const (
	PayloadNone PayloadType = 0
	PayloadSA   PayloadType = 1
	PayloadID   PayloadType = 5
	PayloadHash PayloadType = 8
	PayloadSIG  PayloadType = 9
	PayloadSAK  PayloadType = 15
	PayloadSAT  PayloadType = 16
	PayloadKD   PayloadType = 17
	PayloadSEQ  PayloadType = 18
	PayloadGAP  PayloadType = 19

	// Longer aliases mirror the RFC names.
	PayloadSAKEK       = PayloadSAK
	PayloadSATEK       = PayloadSAT
	PayloadKeyDownload = PayloadKD
	PayloadSequence    = PayloadSEQ
	PayloadSignature   = PayloadSIG
)

// ISAKMP exchange types assigned to GDOI.
const (
	ExchangeGroupKeyPull uint8 = 32
	ExchangeGroupKeyPush uint8 = 33
)

// GDOI protocol identifiers.
const (
	ProtocolIPSECESP uint8 = 1
	ProtocolIPSECAH  uint8 = 2
)

// GDOI signing algorithm identifiers. ECDSA-256 is the only signature
// algorithm accepted by the default profile.
const (
	SIGAlgRSA      uint8 = 1
	SIGAlgDSS      uint8 = 2
	SIGAlgECDSS    uint8 = 3
	SIGAlgECDSA256 uint8 = 4
	SIGAlgECDSA384 uint8 = 5
	SIGAlgECDSA521 uint8 = 6
)

// ESP transform identifiers used in an SA TEK. These are the IANA IPsec ESP
// transform values referenced by RFC 6407.
const (
	TransformDES      uint8 = 2
	Transform3DES     uint8 = 3
	TransformAESCBC   uint8 = 12
	TransformAESCTR   uint8 = 13
	TransformAESCCM8  uint8 = 14
	TransformAESCCM12 uint8 = 15
	TransformAESCCM16 uint8 = 16
	TransformAESGCM8  uint8 = 18
	TransformAESGCM12 uint8 = 19
	TransformAESGCM16 uint8 = 20
)

// IPsec authentication algorithm identifiers.
const (
	AuthHMACMD596  uint16 = 1
	AuthHMACSHA196 uint16 = 2
	AuthHMACSHA256 uint16 = 5
	AuthHMACSHA384 uint16 = 6
	AuthHMACSHA512 uint16 = 7
)

// RFC 2407 IPSEC DOI SA attribute types used in SA TEK payloads.
const (
	AttrSALifeType        uint16 = 1
	AttrSALifeDuration    uint16 = 2
	AttrGroupDescription  uint16 = 3
	AttrEncapsulationMode uint16 = 4
	AttrAuthenticationAlg uint16 = 5
	AttrKeyLength         uint16 = 6
	AttrKeyRound          uint16 = 7
)

// SA life type values.
const (
	SALifeSeconds   uint16 = 1
	SALifeKilobytes uint16 = 2
)

// GDOI key download types.
const (
	KDTypeTEK uint8 = 1
	KDTypeKEK uint8 = 2
	KDTypeLKH uint8 = 3
	KDTypeSID uint8 = 4
)

// Key packet attribute types. TEK and KEK key packets use separate namespaces,
// but the low values intentionally match their RFC 3547 definitions.
const (
	KeyAttrAlgorithm    uint16 = 1 // TEK_ALGORITHM_KEY / KEK_ALGORITHM_KEY
	KeyAttrIntegrity    uint16 = 2 // TEK_INTEGRITY_KEY
	KeyAttrSourceAuth   uint16 = 3 // TEK_SOURCE_AUTH_KEY
	KeyAttrSigAlgorithm uint16 = 2 // SIG_ALGORITHM_KEY in a KEK key packet
)

// GDOI ID payload types are the ISAKMP/IPsec identification type values.
const (
	IDIPv4Address uint8 = 1
	IDFQDN        uint8 = 2
	IDUserFQDN    uint8 = 3
	IDIPv4Subnet  uint8 = 4
	IDIPv6Address uint8 = 5
	IDIPv6Subnet  uint8 = 6
)

const (
	payloadHeaderLen = 4
	isakmpHeaderLen  = 28
	rekeyDomain      = "rekey"
)

var (
	ErrMalformed       = errors.New("gdoi: malformed message")
	ErrBadSignature    = errors.New("gdoi: invalid GCKS signature")
	ErrGroupMismatch   = errors.New("gdoi: group ID mismatch")
	ErrUnknownGroup    = ErrGroupMismatch
	ErrReplay          = errors.New("gdoi: replayed sequence")
	ErrSequence        = errors.New("gdoi: invalid sequence")
	ErrExpiredKey      = errors.New("gdoi: key expired")
	ErrInvalidLifetime = errors.New("gdoi: invalid key lifetime")
	ErrWeakSuite       = errors.New("gdoi: weak or disallowed TEK suite")
	ErrSPIConflict     = errors.New("gdoi: SPI conflict")
	ErrIntegrity       = errors.New("gdoi: symmetric integrity failure")
	ErrKEKUnavailable  = errors.New("gdoi: current KEK unavailable")
	ErrExpiredKEK      = errors.New("gdoi: current KEK expired")
	ErrPolicy          = errors.New("gdoi: policy violation")
	ErrUnsupported     = errors.New("gdoi: unsupported value")
)

// ValidationError adds a stable classification while retaining a wrapped
// sentinel error for errors.Is.
type ValidationError struct {
	Kind   error
	Detail string
}

func (e *ValidationError) Error() string {
	if e.Detail == "" {
		return e.Kind.Error()
	}
	return fmt.Sprintf("%v: %s", e.Kind, e.Detail)
}

func (e *ValidationError) Unwrap() error { return e.Kind }

func wrap(kind error, format string, args ...any) error {
	return &ValidationError{Kind: kind, Detail: fmt.Sprintf(format, args...)}
}

// PayloadType is the GDOI/ISAKMP Next Payload value.
type PayloadType uint8

func (t PayloadType) String() string {
	switch t {
	case PayloadNone:
		return "NONE"
	case PayloadSA:
		return "SA"
	case PayloadID:
		return "ID"
	case PayloadHash:
		return "HASH"
	case PayloadSIG:
		return "SIG"
	case PayloadSAK:
		return "SAK"
	case PayloadSAT:
		return "SAT"
	case PayloadKD:
		return "KD"
	case PayloadSEQ:
		return "SEQ"
	case PayloadGAP:
		return "GAP"
	default:
		return fmt.Sprintf("PAYLOAD(%d)", uint8(t))
	}
}

// Payload is one parsed generic GDOI payload. Raw points at the complete
// payload, including the four-octet generic header. Offset is relative to the
// start of the enclosing message.
type Payload struct {
	Type   PayloadType
	Next   PayloadType
	Body   []byte
	Raw    []byte
	Offset int
}

// GroupID identifies a GDOI group. Type follows the GDOI ID Payload Type
// registry. Data is the identification data.
type GroupID struct {
	Type uint8
	Data []byte
}

func (g GroupID) Key() string {
	return fmt.Sprintf("%d:%x", g.Type, g.Data)
}

func (g GroupID) Equal(other GroupID) bool {
	if g.Type != other.Type || len(g.Data) != len(other.Data) {
		return false
	}
	for i := range g.Data {
		if g.Data[i] != other.Data[i] {
			return false
		}
	}
	return true
}

func (g GroupID) String() string {
	switch g.Type {
	case IDIPv4Address:
		if len(g.Data) == 4 {
			return fmt.Sprintf("ipv4:%d.%d.%d.%d", g.Data[0], g.Data[1], g.Data[2], g.Data[3])
		}
	case IDIPv6Address:
		if len(g.Data) == 16 {
			return fmt.Sprintf("ipv6:%x", g.Data)
		}
	case IDFQDN:
		return "fqdn:" + string(g.Data)
	}
	return fmt.Sprintf("group:%d:%x", g.Type, g.Data)
}

// IDPayload is an ISAKMP/GDOI identification payload.
type IDPayload struct {
	IDType uint8
	Data   []byte
	OID    []byte
}

func (id IDPayload) GroupID() GroupID {
	return GroupID{Type: id.IDType, Data: append([]byte(nil), id.Data...)}
}

// Attribute is an ISAKMP SA attribute. Value is stored as received and may be
// decoded with Uint16.
type Attribute struct {
	Type  uint16
	Value []byte
}

func (a Attribute) Uint16() (uint16, bool) {
	if len(a.Value) != 2 {
		return 0, false
	}
	return binary.BigEndian.Uint16(a.Value), true
}

func (a Attribute) Uint32() (uint32, bool) {
	if len(a.Value) != 4 {
		return 0, false
	}
	return binary.BigEndian.Uint32(a.Value), true
}

// TEKID is the source/destination identity block in an SA KEK/SA TEK payload.
type TEKID struct {
	Type uint8
	Port uint16
	Data []byte
}

// SAKEK is the RFC 6407 SA KEK payload.
type SAKEK struct {
	ProtocolID   uint8
	Source       TEKID
	Destination  TEKID
	SPI          [16]byte
	POPAlgorithm uint16
	POPKeyLength uint16
	Attributes   []Attribute
}

// SATEK is the RFC 6407 SA TEK payload for an IPsec protocol.
type SATEK struct {
	ProtocolID  uint8
	Source      TEKID
	Destination TEKID
	TransformID uint8
	SPI         uint32
	Attributes  []Attribute

	// These fields are populated from the RFC 2407 attributes where present.
	LifetimeSeconds uint32
	KeyBits         int
	AuthAlgorithm   uint16

	// ValidFrom and ValidUntil are optional local admission bounds. They are
	// useful when a caller has activation/deactivation policy outside the wire.
	ValidFrom  time.Time
	ValidUntil time.Time
}

func (s *SATEK) attribute(typ uint16) (Attribute, bool) {
	for _, a := range s.Attributes {
		if a.Type == typ {
			return a, true
		}
	}
	return Attribute{}, false
}

// ParseSATEKAttributes fills the convenience fields from RFC 2407 attributes.
func (s *SATEK) ParseSATEKAttributes() {
	if _, ok := s.attribute(AttrSALifeType); ok {
		// The value is validated by policy; a non-second life type is rejected.
	}
	if a, ok := s.attribute(AttrSALifeDuration); ok {
		if v, ok := a.Uint32(); ok {
			s.LifetimeSeconds = v
		}
	}
	if a, ok := s.attribute(AttrKeyLength); ok {
		if v, ok := a.Uint16(); ok {
			s.KeyBits = int(v)
		}
	}
	if a, ok := s.attribute(AttrAuthenticationAlg); ok {
		if v, ok := a.Uint16(); ok {
			s.AuthAlgorithm = v
		}
	}
}

func (s *SATEK) LifeType() (uint16, bool) {
	a, ok := s.attribute(AttrSALifeType)
	if !ok {
		return 0, false
	}
	return a.Uint16()
}

// KeyPacketAttribute is a Key Download key packet attribute.
type KeyPacketAttribute struct {
	Type  uint16
	Value []byte
}

// KeyPacket is one Key Download key packet.
type KeyPacket struct {
	Type       uint8
	SPI        []byte
	Attributes []KeyPacketAttribute
}

func (p KeyPacket) key(typ uint16) ([]byte, bool) {
	for _, a := range p.Attributes {
		if a.Type == typ {
			return append([]byte(nil), a.Value...), true
		}
	}
	return nil, false
}

// KeyDownload is the RFC 6407 Key Download payload.
type KeyDownload struct {
	Packets []KeyPacket

	// Encrypted reports a protected KD body. Ciphertext is the complete
	// encrypted envelope; Packets is empty until a validator decrypts it.
	Encrypted  bool
	Ciphertext []byte
}

// SEQPayload is the 32-bit GROUPKEY-PUSH sequence number.
type SEQPayload struct {
	Number uint32
}

// SIGPayload is the GDOI signature payload.
type SIGPayload struct {
	Type uint8
	Data []byte
}

// KeyEncryptionKey is the currently active multicast rekey KEK.
type KeyEncryptionKey struct {
	SPI           []byte
	EncryptionKey []byte
	IntegrityKey  []byte
	Lifetime      time.Duration
	ExpiresAt     time.Time
}

func (k *KeyEncryptionKey) hmacKey() []byte {
	if len(k.IntegrityKey) > 0 {
		return k.IntegrityKey
	}
	return k.EncryptionKey
}

// InstalledTEK is the validated TEK material installed in a group state.
type InstalledTEK struct {
	GroupID       GroupID
	SPI           uint32
	TransformID   uint8
	KeyBits       int
	AuthAlgorithm uint16
	Lifetime      time.Duration
	ExpiresAt     time.Time
	EncryptionKey []byte
	IntegrityKey  []byte
	SourceAuthKey []byte
}

// PullMessage is a parsed GROUPKEY-PULL response.
type PullMessage struct {
	RAW         []byte
	Header      *ISAKMPHeader
	Payloads    []Payload
	SA          *Payload
	SAKEK       *SAKEK
	SATEKs      []*SATEK
	KD          *KeyDownload
	SEQ         *SEQPayload
	ID          *IDPayload
	SIG         *SIGPayload
	Hash        []byte
	SignedBytes []byte
	SIGOffset   int
	HashOffset  int
}

// PushMessage is a parsed GROUPKEY-PUSH message.
type PushMessage struct {
	RAW         []byte
	Header      *ISAKMPHeader
	Payloads    []Payload
	SA          *Payload
	SAKEK       *SAKEK
	SATEKs      []*SATEK
	KD          *KeyDownload
	SEQ         *SEQPayload
	ID          *IDPayload
	SIG         *SIGPayload
	Hash        []byte
	SignedBytes []byte
	SIGOffset   int
	HashOffset  int
}

// ISAKMPHeader is the optional 28-octet GDOI ISAKMP header. GDOI uses the
// cookie pair as the Re-key SA SPI.
type ISAKMPHeader struct {
	InitiatorCookie [8]byte
	ResponderCookie [8]byte
	NextPayload     PayloadType
	Version         uint8
	ExchangeType    uint8
	Flags           uint8
	MessageID       uint32
	Length          uint32
}

// GroupKeyPull is an alias kept for callers that prefer the exchange name.
type GroupKeyPull = PullMessage

// GroupKeyPush is an alias kept for callers that prefer the exchange name.
type GroupKeyPush = PushMessage
