package amt

import (
	"encoding/binary"
	"errors"
	"fmt"
	"net"
)

const (
	// AMTPort is the IANA-assigned UDP port for AMT.
	AMTPort = 2268

	// VersionAMT is the only AMT protocol version defined by RFC 7450.
	VersionAMT uint8 = 0

	MACSize          = 6
	NonceSize        = 4
	CommonHeaderSize = 4
	MACHeaderSize    = 12
	GatewayInfoSize  = 18
)

// Type identifies an AMT message type.
type Type uint8

const (
	TypeRelayDiscovery     Type = 0x01
	TypeRelayAdvertisement Type = 0x02
	TypeRequest            Type = 0x03
	TypeMembershipQuery    Type = 0x04
	TypeMembershipUpdate   Type = 0x05
	TypeMulticastData      Type = 0x06
	TypeTeardown           Type = 0x07
)

// Valid reports whether t is one of the seven defined AMT types.
func (t Type) Valid() bool {
	return t >= TypeRelayDiscovery && t <= TypeTeardown
}

// String returns the canonical AMT message name.
func (t Type) String() string {
	switch t {
	case TypeRelayDiscovery:
		return "Relay Discovery"
	case TypeRelayAdvertisement:
		return "Relay Advertisement"
	case TypeRequest:
		return "Request"
	case TypeMembershipQuery:
		return "Membership Query"
	case TypeMembershipUpdate:
		return "Membership Update"
	case TypeMulticastData:
		return "Multicast Data"
	case TypeTeardown:
		return "Teardown"
	default:
		return fmt.Sprintf("Unknown(0x%02x)", uint8(t))
	}
}

var (
	// ErrShortPacket indicates that an AMT datagram is too short.
	ErrShortPacket = errors.New("amt: short AMT packet")
	// ErrBadVersion indicates an unsupported AMT version nibble.
	ErrBadVersion = errors.New("amt: unsupported AMT version")
	// ErrUnknownType indicates an undefined AMT message type.
	ErrUnknownType = errors.New("amt: unknown AMT message type")
	// ErrReservedBits indicates that reserved or undefined flag bits are set.
	ErrReservedBits = errors.New("amt: non-zero reserved bits")
	// ErrLength indicates a message length that does not match its format.
	ErrLength = errors.New("amt: invalid AMT message length")
	// ErrMissingPayload indicates that a required encapsulated payload is absent.
	ErrMissingPayload = errors.New("amt: missing encapsulated payload")
	// ErrWrongType indicates that an operation received an unexpected AMT type.
	ErrWrongType = errors.New("amt: unexpected AMT message type")
)

// GatewayInfo is the optional Gateway Address Fields carried by a Membership
// Query when its G flag is set.
type GatewayInfo struct {
	// Address is the gateway address as observed by the relay. IPv4 addresses
	// are encoded as IPv4-compatible IPv6 addresses (96 zero prefix bits).
	Address net.IP
	Port    uint16
}

// Packet is a decoded AMT datagram. The fields relevant to a particular
// Type are populated; unused fields retain their zero values.
type Packet struct {
	Type    Type
	Version uint8

	// RequestPFlag is the Request P flag: 0 selects IPv4/IGMPv3 and 1 selects
	// IPv6/MLDv2 in the response query.
	RequestPFlag bool

	// QueryLFlag is the Membership Query L (load/shutdown) flag.
	QueryLFlag bool
	// QueryGFlag indicates that GatewayInfo is present in a Query.
	QueryGFlag bool
	Gateway    *GatewayInfo

	// DiscoveryNonce is carried by Relay Discovery and Relay Advertisement.
	DiscoveryNonce uint32
	// RequestNonce is carried by Request and echoed by Query, Update and
	// Teardown.
	RequestNonce uint32

	// MAC is the 48-bit Response MAC in Query, Update and Teardown.
	MAC [MACSize]byte

	// RelayAddress is the address in a Relay Advertisement.
	RelayAddress net.IP

	// Payload is the encapsulated query, membership report or multicast IP
	// datagram, excluding type-specific AMT headers and gateway fields.
	Payload []byte
}

// Nonce returns the nonce appropriate to the packet type.
func (p *Packet) Nonce() uint32 {
	if p.Type == TypeRelayDiscovery || p.Type == TypeRelayAdvertisement {
		return p.DiscoveryNonce
	}
	return p.RequestNonce
}

func encodeVersionType(version uint8, typ Type) byte {
	return (version&0x0f)<<4 | byte(typ)&0x0f
}

func decodeVersionType(first byte) (uint8, Type) {
	return first >> 4, Type(first & 0x0f)
}

func reservedError(typ Type) error {
	return fmt.Errorf("%w in %s", ErrReservedBits, typ)
}

func decodeCompatibleIPv6(raw []byte) net.IP {
	if len(raw) != net.IPv6len {
		return net.IP(append([]byte(nil), raw...))
	}
	for i := 0; i < 12; i++ {
		if raw[i] != 0 {
			return net.IP(append([]byte(nil), raw...))
		}
	}
	return net.IP(append([]byte(nil), raw[12:16]...))
}

func encodeCompatibleIPv6(ip net.IP) ([]byte, error) {
	if v4 := ip.To4(); v4 != nil {
		out := make([]byte, net.IPv6len)
		copy(out[12:], v4)
		return out, nil
	}
	if ip == nil {
		return nil, errors.New("amt: nil gateway address")
	}
	v6 := ip.To16()
	if v6 == nil {
		return nil, fmt.Errorf("amt: invalid gateway address %q", ip.String())
	}
	return append([]byte(nil), v6...), nil
}

// ParsePacket strictly decodes one complete AMT UDP datagram. It validates the
// version nibble, message type, exact per-type length and all reserved bits
// except the defined Request P and Query L/G flags.
func ParsePacket(data []byte) (*Packet, error) {
	if len(data) < CommonHeaderSize {
		return nil, fmt.Errorf("%w: %d bytes", ErrShortPacket, len(data))
	}

	// Keep the parsed packet independent of a reused receive buffer.
	raw := append([]byte(nil), data...)
	version, typ := decodeVersionType(raw[0])
	if version != VersionAMT {
		return nil, fmt.Errorf("%w: got version %d", ErrBadVersion, version)
	}
	if !typ.Valid() {
		return nil, fmt.Errorf("%w: type 0x%02x", ErrUnknownType, typ)
	}

	p := &Packet{Type: typ, Version: version}

	switch typ {
	case TypeRelayDiscovery:
		if len(raw) != 8 {
			return nil, fmt.Errorf("%w: Relay Discovery must be 8 bytes, got %d", ErrLength, len(raw))
		}
		if raw[1] != 0 || raw[2] != 0 || raw[3] != 0 {
			return nil, reservedError(typ)
		}
		p.DiscoveryNonce = binary.BigEndian.Uint32(raw[4:8])

	case TypeRelayAdvertisement:
		if len(raw) != 12 && len(raw) != 24 {
			return nil, fmt.Errorf("%w: Relay Advertisement is 12 or 24 bytes, got %d", ErrLength, len(raw))
		}
		if raw[1] != 0 || raw[2] != 0 || raw[3] != 0 {
			return nil, reservedError(typ)
		}
		p.DiscoveryNonce = binary.BigEndian.Uint32(raw[4:8])
		if len(raw) == 12 {
			p.RelayAddress = net.IP(append([]byte(nil), raw[8:12]...))
		} else {
			p.RelayAddress = net.IP(append([]byte(nil), raw[8:24]...))
		}

	case TypeRequest:
		if len(raw) != 8 {
			return nil, fmt.Errorf("%w: Request must be 8 bytes, got %d", ErrLength, len(raw))
		}
		// Byte 1 carries seven reserved bits followed by the P flag in its
		// least-significant bit. Bytes 2 and 3 are entirely reserved.
		if raw[1]&0xfe != 0 || raw[2] != 0 || raw[3] != 0 {
			return nil, reservedError(typ)
		}
		p.RequestPFlag = raw[1]&0x01 != 0
		p.RequestNonce = binary.BigEndian.Uint32(raw[4:8])

	case TypeMembershipQuery:
		if len(raw) < MACHeaderSize {
			return nil, fmt.Errorf("%w: Membership Query must be at least %d bytes, got %d", ErrLength, MACHeaderSize, len(raw))
		}
		flags := raw[1]
		// Wire byte: G in 0x80, L in 0x40, six reserved bits in 0x3f.
		if flags&0x3f != 0 {
			return nil, reservedError(typ)
		}
		p.QueryGFlag = flags&0x80 != 0
		p.QueryLFlag = flags&0x40 != 0
		copy(p.MAC[:], raw[2:8])
		p.RequestNonce = binary.BigEndian.Uint32(raw[8:12])

		offset := MACHeaderSize
		if p.QueryGFlag {
			if len(raw) < offset+GatewayInfoSize {
				return nil, fmt.Errorf("%w: truncated Gateway Address Fields", ErrLength)
			}
			p.Gateway = &GatewayInfo{
				Address: decodeCompatibleIPv6(raw[offset : offset+net.IPv6len]),
				Port:    binary.BigEndian.Uint16(raw[offset+net.IPv6len : offset+GatewayInfoSize]),
			}
			offset += GatewayInfoSize
		}
		p.Payload = raw[offset:]

	case TypeMembershipUpdate:
		if len(raw) < MACHeaderSize {
			return nil, fmt.Errorf("%w: Membership Update must be at least %d bytes, got %d", ErrLength, MACHeaderSize, len(raw))
		}
		if raw[1] != 0 {
			return nil, reservedError(typ)
		}
		copy(p.MAC[:], raw[2:8])
		p.RequestNonce = binary.BigEndian.Uint32(raw[8:12])
		p.Payload = raw[MACHeaderSize:]
		if len(p.Payload) == 0 {
			return nil, fmt.Errorf("%w: Membership Update", ErrMissingPayload)
		}

	case TypeMulticastData:
		if raw[1] != 0 || raw[2] != 0 || raw[3] != 0 {
			return nil, reservedError(typ)
		}
		p.Payload = raw[CommonHeaderSize:]
		if len(p.Payload) == 0 {
			return nil, fmt.Errorf("%w: Multicast Data", ErrMissingPayload)
		}

	case TypeTeardown:
		if len(raw) != MACHeaderSize {
			return nil, fmt.Errorf("%w: Teardown must be %d bytes, got %d", ErrLength, MACHeaderSize, len(raw))
		}
		if raw[1] != 0 {
			return nil, reservedError(typ)
		}
		copy(p.MAC[:], raw[2:8])
		p.RequestNonce = binary.BigEndian.Uint32(raw[8:12])
	}

	return p, nil
}

// MarshalBinary encodes the packet using the strict AMT wire layout.
func (p *Packet) MarshalBinary() ([]byte, error) {
	if p == nil {
		return nil, errors.New("amt: nil packet")
	}
	if p.Version != VersionAMT {
		return nil, fmt.Errorf("amt: cannot encode version %d", p.Version)
	}
	if !p.Type.Valid() {
		return nil, fmt.Errorf("%w: type 0x%02x", ErrUnknownType, uint8(p.Type))
	}

	switch p.Type {
	case TypeRelayDiscovery:
		buf := make([]byte, 8)
		buf[0] = encodeVersionType(p.Version, p.Type)
		binary.BigEndian.PutUint32(buf[4:8], p.DiscoveryNonce)
		return buf, nil

	case TypeRelayAdvertisement:
		addr, err := canonicalAdvertisementAddress(p.RelayAddress)
		if err != nil {
			return nil, err
		}
		buf := make([]byte, 8+len(addr))
		buf[0] = encodeVersionType(p.Version, p.Type)
		binary.BigEndian.PutUint32(buf[4:8], p.DiscoveryNonce)
		copy(buf[8:], addr)
		return buf, nil

	case TypeRequest:
		buf := make([]byte, 8)
		buf[0] = encodeVersionType(p.Version, p.Type)
		if p.RequestPFlag {
			buf[1] |= 0x01
		}
		binary.BigEndian.PutUint32(buf[4:8], p.RequestNonce)
		return buf, nil

	case TypeMembershipQuery:
		gatewaySize := 0
		var gatewayBytes []byte
		if p.Gateway != nil {
			encoded, err := encodeCompatibleIPv6(p.Gateway.Address)
			if err != nil {
				return nil, err
			}
			gatewayBytes = make([]byte, GatewayInfoSize)
			copy(gatewayBytes[:net.IPv6len], encoded)
			binary.BigEndian.PutUint16(gatewayBytes[net.IPv6len:], p.Gateway.Port)
			gatewaySize = GatewayInfoSize
		}
		buf := make([]byte, MACHeaderSize+gatewaySize+len(p.Payload))
		buf[0] = encodeVersionType(p.Version, p.Type)
		if p.QueryLFlag {
			buf[1] |= 0x40
		}
		if p.Gateway != nil || p.QueryGFlag {
			buf[1] |= 0x80
		}
		copy(buf[2:8], p.MAC[:])
		binary.BigEndian.PutUint32(buf[8:12], p.RequestNonce)
		offset := MACHeaderSize
		if gatewaySize > 0 {
			copy(buf[offset:offset+gatewaySize], gatewayBytes)
			offset += gatewaySize
		}
		copy(buf[offset:], p.Payload)
		return buf, nil

	case TypeMembershipUpdate:
		if len(p.Payload) == 0 {
			return nil, fmt.Errorf("%w: Membership Update", ErrMissingPayload)
		}
		buf := make([]byte, MACHeaderSize+len(p.Payload))
		buf[0] = encodeVersionType(p.Version, p.Type)
		copy(buf[2:8], p.MAC[:])
		binary.BigEndian.PutUint32(buf[8:12], p.RequestNonce)
		copy(buf[MACHeaderSize:], p.Payload)
		return buf, nil

	case TypeMulticastData:
		if len(p.Payload) == 0 {
			return nil, fmt.Errorf("%w: Multicast Data", ErrMissingPayload)
		}
		buf := make([]byte, CommonHeaderSize+len(p.Payload))
		buf[0] = encodeVersionType(p.Version, p.Type)
		copy(buf[CommonHeaderSize:], p.Payload)
		return buf, nil

	case TypeTeardown:
		buf := make([]byte, MACHeaderSize)
		buf[0] = encodeVersionType(p.Version, p.Type)
		copy(buf[2:8], p.MAC[:])
		binary.BigEndian.PutUint32(buf[8:12], p.RequestNonce)
		return buf, nil
	}

	return nil, fmt.Errorf("%w: %s", ErrUnknownType, p.Type)
}

// Bytes is a convenience wrapper around MarshalBinary.
func (p *Packet) Bytes() []byte {
	b, err := p.MarshalBinary()
	if err != nil {
		panic(err)
	}
	return b
}

func canonicalAdvertisementAddress(ip net.IP) ([]byte, error) {
	if v4 := ip.To4(); v4 != nil {
		return append([]byte(nil), v4...), nil
	}
	if ip == nil {
		return nil, errors.New("amt: nil relay address")
	}
	v6 := ip.To16()
	if v6 == nil {
		return nil, fmt.Errorf("amt: invalid relay address %q", ip.String())
	}
	return append([]byte(nil), v6...), nil
}
