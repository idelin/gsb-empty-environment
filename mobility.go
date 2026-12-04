// Package mip6rrp implements the Mobile IPv6 Return Routability Procedure
// (RRP) and correspondent-node binding authentication from RFC 6275.
//
// The package only depends on the Go standard library. It is intended to be
// embedded in an IPv6 host or network stack that already has the IPv6
// addresses associated with a received Mobility Header.
package mip6rrp

import (
	"encoding/binary"
	"fmt"
	"net/netip"
)

const (
	// NextHeaderMobility is the IPv6 Next Header value for a Mobility Header.
	NextHeaderMobility = 135
	// NextHeaderNoNext is the Payload Proto value used by standalone
	// Mobility Header messages that carry no following header.
	NextHeaderNoNext = 59

	mobilityHeaderFixedLen = 8
)

// MHType is the Mobility Header type.
type MHType uint8

const (
	MHTypeBindingRefreshRequest MHType = 0
	MHTypeHomeTestInit          MHType = 1
	MHTypeCareOfTestInit        MHType = 2
	MHTypeHomeTest              MHType = 3
	MHTypeCareOfTest            MHType = 4
	MHTypeBindingUpdate         MHType = 5
	MHTypeBindingAck            MHType = 6
	MHTypeBindingError          MHType = 7
)

func (t MHType) String() string {
	switch t {
	case MHTypeBindingRefreshRequest:
		return "Binding Refresh Request"
	case MHTypeHomeTestInit:
		return "Home Test Init"
	case MHTypeCareOfTestInit:
		return "Care-of Test Init"
	case MHTypeHomeTest:
		return "Home Test"
	case MHTypeCareOfTest:
		return "Care-of Test"
	case MHTypeBindingUpdate:
		return "Binding Update"
	case MHTypeBindingAck:
		return "Binding Acknowledgement"
	case MHTypeBindingError:
		return "Binding Error"
	default:
		return fmt.Sprintf("Mobility Header type %d", uint8(t))
	}
}

// MobilityOptionType is a Mobility Header option type.
type MobilityOptionType uint8

const (
	MobilityOptionPad1                 MobilityOptionType = 0
	MobilityOptionPadN                 MobilityOptionType = 1
	MobilityOptionBindingRefreshAdvice MobilityOptionType = 2
	MobilityOptionAlternateCareOfAddr  MobilityOptionType = 3
	MobilityOptionNonceIndices         MobilityOptionType = 4
	MobilityOptionBindingAuthData      MobilityOptionType = 5
)

// MobilityOption is a TLV mobility option. Data excludes the Type and Length
// fields. Pad1 has an empty Data slice. Offset is the byte offset of the
// option from the beginning of the Mobility Header; parsing sets it.
type MobilityOption struct {
	Type   MobilityOptionType
	Data   []byte
	Offset int
}

func (o MobilityOption) isPadding() bool {
	return o.Type == MobilityOptionPad1 || o.Type == MobilityOptionPadN
}

// BindingUpdateFlags is the 16-bit flag field of a Binding Update.
type BindingUpdateFlags uint16

const (
	BindingUpdateFlagAcknowledge      BindingUpdateFlags = 0x8000
	BindingUpdateFlagHomeRegistration BindingUpdateFlags = 0x4000
	BindingUpdateFlagLinkLocal        BindingUpdateFlags = 0x2000
	BindingUpdateFlagKeyManagement    BindingUpdateFlags = 0x1000
)

// BindingAckFlags is the flag byte of a Binding Acknowledgement. The K bit is
// the only RFC 6275 flag; other bits are reserved there and used by extensions.
type BindingAckFlags uint8

const (
	BindingAckFlagKeyManagement BindingAckFlags = 0x80
)

// BindingStatus is the status byte in a Binding Acknowledgement.
type BindingStatus uint8

const (
	BindingStatusSuccess                     BindingStatus = 0
	BindingStatusPrefixDiscoveryNecessary    BindingStatus = 1
	BindingStatusInsufficientResources       BindingStatus = 128
	BindingStatusUnsupportedRegistration     BindingStatus = 129
	BindingStatusNotHomeSubnet               BindingStatus = 130
	BindingStatusNotAuthorizedForBinding     BindingStatus = 131
	BindingStatusSequenceNumberOutOfWindow   BindingStatus = 132
	BindingStatusBindingNotFound             BindingStatus = 133
	BindingStatusInvalidBindingAuthorization BindingStatus = 134
)

// MobilityMessage is a parsed Mobility Header. Fixed contains the type-specific
// fixed message data and Options contains the trailing mobility options.
type MobilityMessage struct {
	PayloadProto uint8
	HdrExtLen    uint8
	Type         MHType
	Reserved     uint8
	Checksum     uint16
	Fixed        []byte
	Options      []MobilityOption

	raw []byte
}

// Raw returns a copy of the complete Mobility Header bytes.
func (m *MobilityMessage) Raw() []byte {
	if m == nil {
		return nil
	}
	return append([]byte(nil), m.raw...)
}

func fixedMessageDataLen(t MHType) (int, error) {
	switch t {
	case MHTypeBindingRefreshRequest:
		return 0, nil
	case MHTypeHomeTestInit, MHTypeCareOfTestInit:
		return 10, nil
	case MHTypeHomeTest, MHTypeCareOfTest:
		return 18, nil
	case MHTypeBindingUpdate, MHTypeBindingAck:
		return 8, nil
	case MHTypeBindingError:
		return 8, nil
	default:
		return 0, fmt.Errorf("%w: %d", ErrUnsupportedMobilityType, uint8(t))
	}
}

// ParseMobilityMessage parses the first Mobility Header in b. Additional bytes
// after the header are ignored so callers can pass a larger extension-header
// buffer.
func ParseMobilityMessage(b []byte) (*MobilityMessage, error) {
	if len(b) < mobilityHeaderFixedLen {
		return nil, fmt.Errorf("%w: need %d bytes, have %d", ErrTruncatedMobilityHeader, mobilityHeaderFixedLen, len(b))
	}
	total := (int(b[1]) + 1) * 8
	if total < mobilityHeaderFixedLen || len(b) < total {
		return nil, fmt.Errorf("%w: declared %d bytes, have %d", ErrTruncatedMobilityHeader, total, len(b))
	}

	t := MHType(b[2])
	fixedLen, err := fixedMessageDataLen(t)
	if err != nil {
		return nil, err
	}
	if mobilityHeaderFixedLen+fixedLen > total {
		return nil, fmt.Errorf("%w: fixed data does not fit in header", ErrTruncatedMobilityHeader)
	}

	raw := b[:total]
	fixed := append([]byte(nil), raw[mobilityHeaderFixedLen:mobilityHeaderFixedLen+fixedLen]...)
	options, err := parseMobilityOptions(raw, mobilityHeaderFixedLen+fixedLen, total)
	if err != nil {
		return nil, err
	}

	return &MobilityMessage{
		PayloadProto: raw[0],
		HdrExtLen:    raw[1],
		Type:         t,
		Reserved:     raw[3],
		Checksum:     binary.BigEndian.Uint16(raw[4:6]),
		Fixed:        fixed,
		Options:      options,
		raw:          append([]byte(nil), raw...),
	}, nil
}

func parseMobilityOptions(header []byte, start, end int) ([]MobilityOption, error) {
	var options []MobilityOption
	for pos := start; pos < end; {
		typ := MobilityOptionType(header[pos])
		offset := pos
		pos++
		if typ == MobilityOptionPad1 {
			options = append(options, MobilityOption{Type: typ, Offset: offset})
			continue
		}
		if pos >= end {
			return nil, fmt.Errorf("%w: option type %d has no length byte", ErrMalformedMobilityOption, typ)
		}
		n := int(header[pos])
		pos++
		if n > end-pos {
			return nil, fmt.Errorf("%w: option type %d length %d exceeds header", ErrMalformedMobilityOption, typ, n)
		}
		options = append(options, MobilityOption{
			Type:   typ,
			Data:   append([]byte(nil), header[pos:pos+n]...),
			Offset: offset,
		})
		pos += n
	}
	return options, nil
}

func marshalMobilityOptions(options []MobilityOption) ([]byte, error) {
	var out []byte
	for _, opt := range options {
		if opt.Type == MobilityOptionPad1 {
			if len(opt.Data) != 0 {
				return nil, fmt.Errorf("%w: Pad1 carries data", ErrMalformedMobilityOption)
			}
			out = append(out, byte(opt.Type))
			continue
		}
		if len(opt.Data) > 255 {
			return nil, fmt.Errorf("%w: option type %d data is too long", ErrMalformedMobilityOption, opt.Type)
		}
		out = append(out, byte(opt.Type), byte(len(opt.Data)))
		out = append(out, opt.Data...)
	}
	return out, nil
}

func paddingOption(n int) (MobilityOption, bool) {
	switch {
	case n <= 0:
		return MobilityOption{}, false
	case n == 1:
		return MobilityOption{Type: MobilityOptionPad1}, true
	default:
		return MobilityOption{
			Type: MobilityOptionPadN,
			Data: make([]byte, n-2),
		}, true
	}
}

func optionsHave(options []MobilityOption, typ MobilityOptionType) bool {
	for _, opt := range options {
		if opt.Type == typ {
			return true
		}
	}
	return false
}

func stripPaddingAndAuth(options []MobilityOption) []MobilityOption {
	out := make([]MobilityOption, 0, len(options))
	for _, opt := range options {
		if opt.isPadding() || opt.Type == MobilityOptionBindingAuthData {
			continue
		}
		out = append(out, opt)
	}
	return out
}

func encodeMobilityHeader(t MHType, reserved uint8, fixed []byte, options []MobilityOption) ([]byte, error) {
	fixedLen, err := fixedMessageDataLen(t)
	if err != nil {
		return nil, err
	}
	if len(fixed) != fixedLen {
		return nil, fmt.Errorf("%w: type %s fixed data is %d bytes, want %d", ErrMalformedMobilityHeader, t, len(fixed), fixedLen)
	}

	opts, err := marshalMobilityOptions(options)
	if err != nil {
		return nil, err
	}

	hasAuth := optionsHave(options, MobilityOptionBindingAuthData)
	totalWithoutPad := mobilityHeaderFixedLen + len(fixed) + len(opts)
	if hasAuth {
		authCount := 0
		for _, opt := range options {
			if opt.Type == MobilityOptionBindingAuthData {
				authCount++
			}
		}
		if authCount != 1 || len(options) == 0 || options[len(options)-1].Type != MobilityOptionBindingAuthData {
			return nil, ErrAuthOptionNotLast
		}
		if len(options[len(options)-1].Data) != 12 {
			return nil, ErrInvalidAuthenticatorLength
		}
		if totalWithoutPad%8 != 0 {
			return nil, fmt.Errorf("%w: authenticated message is not 8-octet aligned", ErrMalformedMobilityHeader)
		}
	} else if padN := (8 - totalWithoutPad%8) % 8; padN != 0 {
		pad, ok := paddingOption(padN)
		if ok {
			options = append(options, pad)
			opts, err = marshalMobilityOptions(options)
			if err != nil {
				return nil, err
			}
		}
	}

	total := mobilityHeaderFixedLen + len(fixed) + len(opts)
	if total%8 != 0 || total > 2048 {
		return nil, fmt.Errorf("%w: invalid Mobility Header length %d", ErrMalformedMobilityHeader, total)
	}

	out := make([]byte, total)
	out[0] = NextHeaderNoNext
	out[1] = byte(total/8 - 1)
	out[2] = byte(t)
	out[3] = reserved
	// The checksum is intentionally left zero. Call SetChecksum with the
	// packet's IPv6 source and destination before transmitting.
	copy(out[mobilityHeaderFixedLen:], fixed)
	copy(out[mobilityHeaderFixedLen+len(fixed):], opts)
	return out, nil
}

// HomeTestInit is an RFC 6275 Home Test Init message.
type HomeTestInit struct {
	HomeInitCookie uint64
	Options        []MobilityOption
}

func (m *HomeTestInit) MarshalBinary() ([]byte, error) {
	fixed := make([]byte, 10)
	binary.BigEndian.PutUint64(fixed[2:], m.HomeInitCookie)
	return encodeMobilityHeader(MHTypeHomeTestInit, 0, fixed, m.Options)
}

func ParseHomeTestInit(b []byte) (*HomeTestInit, error) {
	msg, err := ParseMobilityMessage(b)
	if err != nil {
		return nil, err
	}
	if msg.Type != MHTypeHomeTestInit {
		return nil, fmt.Errorf("%w: got %s", ErrUnexpectedMobilityType, msg.Type)
	}
	return &HomeTestInit{
		HomeInitCookie: binary.BigEndian.Uint64(msg.Fixed[2:10]),
		Options:        msg.Options,
	}, nil
}

// CareOfTestInit is an RFC 6275 Care-of Test Init message.
type CareOfTestInit struct {
	CareOfInitCookie uint64
	Options          []MobilityOption
}

func (m *CareOfTestInit) MarshalBinary() ([]byte, error) {
	fixed := make([]byte, 10)
	binary.BigEndian.PutUint64(fixed[2:], m.CareOfInitCookie)
	return encodeMobilityHeader(MHTypeCareOfTestInit, 0, fixed, m.Options)
}

func ParseCareOfTestInit(b []byte) (*CareOfTestInit, error) {
	msg, err := ParseMobilityMessage(b)
	if err != nil {
		return nil, err
	}
	if msg.Type != MHTypeCareOfTestInit {
		return nil, fmt.Errorf("%w: got %s", ErrUnexpectedMobilityType, msg.Type)
	}
	return &CareOfTestInit{
		CareOfInitCookie: binary.BigEndian.Uint64(msg.Fixed[2:10]),
		Options:          msg.Options,
	}, nil
}

// HomeTest is an RFC 6275 Home Test response.
type HomeTest struct {
	HomeNonceIndex  uint16
	HomeInitCookie  uint64
	HomeKeygenToken Token
	Options         []MobilityOption
}

func (m *HomeTest) MarshalBinary() ([]byte, error) {
	fixed := make([]byte, 18)
	binary.BigEndian.PutUint16(fixed[0:2], m.HomeNonceIndex)
	binary.BigEndian.PutUint64(fixed[2:10], m.HomeInitCookie)
	copy(fixed[10:18], m.HomeKeygenToken[:])
	return encodeMobilityHeader(MHTypeHomeTest, 0, fixed, m.Options)
}

func ParseHomeTest(b []byte) (*HomeTest, error) {
	msg, err := ParseMobilityMessage(b)
	if err != nil {
		return nil, err
	}
	if msg.Type != MHTypeHomeTest {
		return nil, fmt.Errorf("%w: got %s", ErrUnexpectedMobilityType, msg.Type)
	}
	out := &HomeTest{
		HomeNonceIndex: binary.BigEndian.Uint16(msg.Fixed[0:2]),
		HomeInitCookie: binary.BigEndian.Uint64(msg.Fixed[2:10]),
		Options:        msg.Options,
	}
	copy(out.HomeKeygenToken[:], msg.Fixed[10:18])
	return out, nil
}

// CareOfTest is an RFC 6275 Care-of Test response.
type CareOfTest struct {
	CareOfNonceIndex  uint16
	CareOfInitCookie  uint64
	CareOfKeygenToken Token
	Options           []MobilityOption
}

func (m *CareOfTest) MarshalBinary() ([]byte, error) {
	fixed := make([]byte, 18)
	binary.BigEndian.PutUint16(fixed[0:2], m.CareOfNonceIndex)
	binary.BigEndian.PutUint64(fixed[2:10], m.CareOfInitCookie)
	copy(fixed[10:18], m.CareOfKeygenToken[:])
	return encodeMobilityHeader(MHTypeCareOfTest, 0, fixed, m.Options)
}

func ParseCareOfTest(b []byte) (*CareOfTest, error) {
	msg, err := ParseMobilityMessage(b)
	if err != nil {
		return nil, err
	}
	if msg.Type != MHTypeCareOfTest {
		return nil, fmt.Errorf("%w: got %s", ErrUnexpectedMobilityType, msg.Type)
	}
	out := &CareOfTest{
		CareOfNonceIndex: binary.BigEndian.Uint16(msg.Fixed[0:2]),
		CareOfInitCookie: binary.BigEndian.Uint64(msg.Fixed[2:10]),
		Options:          msg.Options,
	}
	copy(out.CareOfKeygenToken[:], msg.Fixed[10:18])
	return out, nil
}

// BindingUpdate is an RFC 6275 Binding Update message.
type BindingUpdate struct {
	Sequence uint16
	Flags    BindingUpdateFlags
	Lifetime uint32
	Options  []MobilityOption

	raw []byte
}

func (m *BindingUpdate) MarshalBinary() ([]byte, error) {
	fixed := make([]byte, 8)
	binary.BigEndian.PutUint16(fixed[0:2], m.Sequence)
	binary.BigEndian.PutUint16(fixed[2:4], uint16(m.Flags))
	binary.BigEndian.PutUint32(fixed[4:8], m.Lifetime)
	return encodeMobilityHeader(MHTypeBindingUpdate, 0, fixed, m.Options)
}

func ParseBindingUpdate(b []byte) (*BindingUpdate, error) {
	msg, err := ParseMobilityMessage(b)
	if err != nil {
		return nil, err
	}
	if msg.Type != MHTypeBindingUpdate {
		return nil, fmt.Errorf("%w: got %s", ErrUnexpectedMobilityType, msg.Type)
	}
	out := &BindingUpdate{
		Sequence: binary.BigEndian.Uint16(msg.Fixed[0:2]),
		Flags:    BindingUpdateFlags(binary.BigEndian.Uint16(msg.Fixed[2:4])),
		Lifetime: binary.BigEndian.Uint32(msg.Fixed[4:8]),
		Options:  msg.Options,
		raw:      msg.Raw(),
	}
	return out, nil
}

// NonceIndices returns the home and care-of nonce indices from the mandatory
// Nonce Indices option. It rejects duplicate or malformed options.
func (m *BindingUpdate) NonceIndices() (home, careOf uint16, err error) {
	var found bool
	for _, opt := range m.Options {
		if opt.Type != MobilityOptionNonceIndices {
			continue
		}
		if found {
			return 0, 0, ErrDuplicateNonceIndices
		}
		if len(opt.Data) != 4 {
			return 0, 0, fmt.Errorf("%w: Nonce Indices option length %d", ErrMalformedMobilityOption, len(opt.Data))
		}
		found = true
		home = binary.BigEndian.Uint16(opt.Data[0:2])
		careOf = binary.BigEndian.Uint16(opt.Data[2:4])
	}
	if !found {
		return 0, 0, ErrMissingNonceIndices
	}
	return home, careOf, nil
}

// AlternateCareOfAddress returns the Alternate Care-of Address option, if any.
func (m *BindingUpdate) AlternateCareOfAddress() (netip.Addr, bool, error) {
	var (
		found bool
		addr  netip.Addr
	)
	for _, opt := range m.Options {
		if opt.Type != MobilityOptionAlternateCareOfAddr {
			continue
		}
		if found {
			return netip.Addr{}, false, ErrDuplicateAlternateCareOfAddr
		}
		if len(opt.Data) != 16 {
			return netip.Addr{}, false, fmt.Errorf("%w: Alternate Care-of Address option length %d", ErrMalformedMobilityOption, len(opt.Data))
		}
		var a16 [16]byte
		copy(a16[:], opt.Data)
		a := netip.AddrFrom16(a16)
		found = true
		addr = a
	}
	return addr, found, nil
}

// Authenticator returns the Binding Authorization Data authenticator and its
// offset in the complete Mobility Header. The option must contain exactly 12
// authentication octets and must have no trailing option or padding.
func (m *BindingUpdate) Authenticator() (Token96, int, error) {
	raw := m.raw
	if len(raw) == 0 {
		var err error
		raw, err = m.MarshalBinary()
		if err != nil {
			return Token96{}, 0, err
		}
	}
	msg, err := ParseMobilityMessage(raw)
	if err != nil {
		return Token96{}, 0, err
	}
	return authenticatorFromMessage(msg)
}

func authenticatorFromMessage(msg *MobilityMessage) (Token96, int, error) {
	var out Token96
	var (
		found  bool
		offset int
	)
	for _, opt := range msg.Options {
		if opt.Type != MobilityOptionBindingAuthData {
			continue
		}
		if found {
			return out, 0, ErrDuplicateAuthenticator
		}
		if len(opt.Data) != len(out) {
			return out, 0, fmt.Errorf("%w: authenticator length %d", ErrInvalidAuthenticatorLength, len(opt.Data))
		}
		authEnd := opt.Offset + 2 + len(opt.Data)
		if authEnd != len(msg.raw) {
			return out, 0, ErrAuthOptionNotLast
		}
		copy(out[:], opt.Data)
		found = true
		offset = opt.Offset
	}
	if !found {
		return out, 0, ErrMissingAuthenticator
	}
	return out, offset, nil
}

// MarshalAuthenticated builds a complete Binding Update with a Binding
// Authorization Data option as its last option. Existing padding and
// authenticator options are replaced.
//
// The checksum is left zero; use SetChecksum after signing if transmitting
// over IPv6. AuthenticateBindingUpdate accepts either the transmitted checksum
// or a zeroed checksum field.
func (m *BindingUpdate) MarshalAuthenticated(
	careOfAddr netip.Addr,
	correspondentAddr netip.Addr,
	kbm []byte,
	hashAlg HashAlgorithm,
) ([]byte, error) {
	fixed := make([]byte, 8)
	binary.BigEndian.PutUint16(fixed[0:2], m.Sequence)
	binary.BigEndian.PutUint16(fixed[2:4], uint16(m.Flags))
	binary.BigEndian.PutUint32(fixed[4:8], m.Lifetime)

	prefix, err := buildPrefixWithPadding(MHTypeBindingUpdate, fixed, m.Options, 14)
	if err != nil {
		return nil, err
	}
	auth, err := bindingAuthenticator(hashAlg, kbm, careOfAddr, correspondentAddr, prefix)
	if err != nil {
		return nil, err
	}
	return append(prefix, authOption(auth[:])...), nil
}

// BindingAcknowledgement is an RFC 6275 Binding Acknowledgement message.
type BindingAcknowledgement struct {
	Status   BindingStatus
	Flags    BindingAckFlags
	Sequence uint16
	Lifetime uint32
	Options  []MobilityOption
}

func (m *BindingAcknowledgement) MarshalBinary() ([]byte, error) {
	fixed := make([]byte, 8)
	fixed[0] = byte(m.Status)
	fixed[1] = byte(m.Flags)
	binary.BigEndian.PutUint16(fixed[2:4], m.Sequence)
	binary.BigEndian.PutUint32(fixed[4:8], m.Lifetime)
	return encodeMobilityHeader(MHTypeBindingAck, 0, fixed, m.Options)
}

func ParseBindingAcknowledgement(b []byte) (*BindingAcknowledgement, error) {
	msg, err := ParseMobilityMessage(b)
	if err != nil {
		return nil, err
	}
	if msg.Type != MHTypeBindingAck {
		return nil, fmt.Errorf("%w: got %s", ErrUnexpectedMobilityType, msg.Type)
	}
	return &BindingAcknowledgement{
		Status:   BindingStatus(msg.Fixed[0]),
		Flags:    BindingAckFlags(msg.Fixed[1]),
		Sequence: binary.BigEndian.Uint16(msg.Fixed[2:4]),
		Lifetime: binary.BigEndian.Uint32(msg.Fixed[4:8]),
		Options:  msg.Options,
	}, nil
}

// MarshalAuthenticated builds a complete Binding Acknowledgement protected by
// a Binding Authorization Data option.
func (m *BindingAcknowledgement) MarshalAuthenticated(
	careOfAddr netip.Addr,
	correspondentAddr netip.Addr,
	kbm []byte,
	hashAlg HashAlgorithm,
) ([]byte, error) {
	fixed := make([]byte, 8)
	fixed[0] = byte(m.Status)
	fixed[1] = byte(m.Flags)
	binary.BigEndian.PutUint16(fixed[2:4], m.Sequence)
	binary.BigEndian.PutUint32(fixed[4:8], m.Lifetime)

	prefix, err := buildPrefixWithPadding(MHTypeBindingAck, fixed, m.Options, 14)
	if err != nil {
		return nil, err
	}
	auth, err := bindingAuthenticator(hashAlg, kbm, careOfAddr, correspondentAddr, prefix)
	if err != nil {
		return nil, err
	}
	return append(prefix, authOption(auth[:])...), nil
}

func buildPrefixWithPadding(t MHType, fixed []byte, options []MobilityOption, authOptionLen int) ([]byte, error) {
	fixedLen, err := fixedMessageDataLen(t)
	if err != nil {
		return nil, err
	}
	if len(fixed) != fixedLen {
		return nil, fmt.Errorf("%w: type %s fixed data is %d bytes, want %d", ErrMalformedMobilityHeader, t, len(fixed), fixedLen)
	}
	options = stripPaddingAndAuth(options)
	opts, err := marshalMobilityOptions(options)
	if err != nil {
		return nil, err
	}
	withoutAuth := mobilityHeaderFixedLen + len(fixed) + len(opts)
	authPad := (8 - (withoutAuth+authOptionLen)%8) % 8
	total := withoutAuth + authPad + authOptionLen
	if total%8 != 0 || total > 2048 {
		return nil, fmt.Errorf("%w: invalid authenticated Mobility Header length %d", ErrMalformedMobilityHeader, total)
	}

	out := make([]byte, withoutAuth+authPad)
	out[0] = NextHeaderNoNext
	out[1] = byte(total/8 - 1)
	out[2] = byte(t)
	copy(out[mobilityHeaderFixedLen:], fixed)
	copy(out[mobilityHeaderFixedLen+len(fixed):], opts)
	if authPad != 0 {
		pad, ok := paddingOption(authPad)
		if !ok {
			return nil, ErrMalformedMobilityHeader
		}
		padBytes, err := marshalMobilityOptions([]MobilityOption{pad})
		if err != nil {
			return nil, err
		}
		copy(out[withoutAuth:], padBytes)
	}
	return out, nil
}

func authOption(auth []byte) []byte {
	out := make([]byte, 2+len(auth))
	out[0] = byte(MobilityOptionBindingAuthData)
	out[1] = byte(len(auth))
	copy(out[2:], auth)
	return out
}

// SetChecksum computes and stores the Mobility Header checksum using the IPv6
// pseudo-header for src and dst.
func SetChecksum(mobilityHeader []byte, src, dst netip.Addr) error {
	if len(mobilityHeader) < mobilityHeaderFixedLen {
		return ErrMalformedMobilityHeader
	}
	sum, err := mobilityChecksum(mobilityHeader, src, dst)
	if err != nil {
		return err
	}
	binary.BigEndian.PutUint16(mobilityHeader[4:6], sum)
	return nil
}

// VerifyChecksum verifies the Mobility Header checksum.
func VerifyChecksum(mobilityHeader []byte, src, dst netip.Addr) error {
	if len(mobilityHeader) < mobilityHeaderFixedLen {
		return ErrMalformedMobilityHeader
	}
	want, err := mobilityChecksum(mobilityHeader, src, dst)
	if err != nil {
		return err
	}
	got := binary.BigEndian.Uint16(mobilityHeader[4:6])
	if got != want {
		return fmt.Errorf("%w: got 0x%04x want 0x%04x", ErrBadMobilityChecksum, got, want)
	}
	return nil
}

func mobilityChecksum(mobilityHeader []byte, src, dst netip.Addr) (uint16, error) {
	if !src.IsValid() || !dst.IsValid() || !src.Is6() || !dst.Is6() {
		return 0, ErrInvalidIPv6Address
	}
	// Unmap any IPv4-mapped addresses so the pseudo-header is 16 bytes.
	sa := src.As16()
	da := dst.As16()
	length := uint32(len(mobilityHeader))

	zeroed := append([]byte(nil), mobilityHeader...)
	zeroed[4], zeroed[5] = 0, 0

	var buf []byte
	buf = append(buf, sa[:]...)
	buf = append(buf, da[:]...)
	var l [4]byte
	binary.BigEndian.PutUint32(l[:], length)
	buf = append(buf, l[:]...)
	buf = append(buf, 0, 0, 0)
	buf = append(buf, NextHeaderMobility)
	buf = append(buf, zeroed...)
	if len(buf)%2 != 0 {
		buf = append(buf, 0)
	}
	var sum uint32
	for i := 0; i < len(buf); i += 2 {
		sum += uint32(binary.BigEndian.Uint16(buf[i : i+2]))
	}
	for sum>>16 != 0 {
		sum = (sum & 0xffff) + (sum >> 16)
	}
	return ^uint16(sum), nil
}

// AuthenticateBindingUpdate verifies kbm against a complete Binding Update.
// The Mobility Header checksum may be transmitted as-is or zeroed.
func AuthenticateBindingUpdate(
	m *BindingUpdate,
	raw []byte,
	careOfAddr netip.Addr,
	correspondentAddr netip.Addr,
	kbm []byte,
	hashAlg HashAlgorithm,
) error {
	if len(raw) == 0 && m != nil {
		raw = m.raw
		if len(raw) == 0 {
			var err error
			raw, err = m.MarshalBinary()
			if err != nil {
				return err
			}
		}
	}
	msg, err := ParseMobilityMessage(raw)
	if err != nil {
		return err
	}
	if msg.Type != MHTypeBindingUpdate {
		return ErrUnexpectedMobilityType
	}
	auth, offset, err := authenticatorFromMessage(msg)
	if err != nil {
		return err
	}
	expected, err := bindingAuthenticator(hashAlg, kbm, careOfAddr, correspondentAddr, raw[:offset])
	if err != nil {
		return err
	}
	if constantTimeEqual(auth[:], expected[:]) {
		return nil
	}

	// Some stacks authenticate while the Mobility Header checksum is still zero
	// and fill the checksum afterwards. Accept that interoperable form as well.
	zeroed := append([]byte(nil), raw[:offset]...)
	zeroed[4], zeroed[5] = 0, 0
	expected, err = bindingAuthenticator(hashAlg, kbm, careOfAddr, correspondentAddr, zeroed)
	if err != nil {
		return err
	}
	if constantTimeEqual(auth[:], expected[:]) {
		return nil
	}
	return ErrInvalidAuthenticator
}

// AuthenticateBindingAcknowledgement verifies kbm against a complete Binding
// Acknowledgement.
func AuthenticateBindingAcknowledgement(
	m *BindingAcknowledgement,
	raw []byte,
	careOfAddr netip.Addr,
	correspondentAddr netip.Addr,
	kbm []byte,
	hashAlg HashAlgorithm,
) error {
	if len(raw) == 0 && m != nil {
		var err error
		raw, err = m.MarshalBinary()
		if err != nil {
			return err
		}
	}
	msg, err := ParseMobilityMessage(raw)
	if err != nil {
		return err
	}
	if msg.Type != MHTypeBindingAck {
		return ErrUnexpectedMobilityType
	}
	auth, offset, err := authenticatorFromMessage(msg)
	if err != nil {
		return err
	}
	expected, err := bindingAuthenticator(hashAlg, kbm, careOfAddr, correspondentAddr, raw[:offset])
	if err != nil {
		return err
	}
	if constantTimeEqual(auth[:], expected[:]) {
		return nil
	}
	zeroed := append([]byte(nil), raw[:offset]...)
	zeroed[4], zeroed[5] = 0, 0
	expected, err = bindingAuthenticator(hashAlg, kbm, careOfAddr, correspondentAddr, zeroed)
	if err != nil {
		return err
	}
	if constantTimeEqual(auth[:], expected[:]) {
		return nil
	}
	return ErrInvalidAuthenticator
}
