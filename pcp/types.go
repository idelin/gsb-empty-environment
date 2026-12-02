package pcp

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"net"
)

const (
	// ProtocolVersion is the PCP version defined by RFC 6887.
	ProtocolVersion uint8 = 2

	// HeaderSize is the fixed common request/response header size.
	HeaderSize = 24

	// MapPayloadSize is the MAP/PEER common opcode-specific size.
	MapPayloadSize = 36

	// PeerPayloadSize includes the PEER remote endpoint fields.
	PeerPayloadSize = 56

	// MaxMessageSize is the maximum PCP UDP payload size.
	MaxMessageSize = 1100

	requestResponseBit byte = 0x80
	opcodeMask         byte = 0x7f
	optionOptionalBit  byte = 0x80
)

// Opcode identifies a PCP operation in the seven-bit Opcode field.
type Opcode uint8

const (
	OpAnnounce Opcode = 0
	OpMap      Opcode = 1
	OpPeer     Opcode = 2
)

// String returns the RFC 6887 opcode name.
func (o Opcode) String() string {
	switch o {
	case OpAnnounce:
		return "ANNOUNCE"
	case OpMap:
		return "MAP"
	case OpPeer:
		return "PEER"
	default:
		return fmt.Sprintf("OPCODE(%d)", uint8(o))
	}
}

// ResultCode is a PCP response result code.
type ResultCode uint8

const (
	ResultSuccess               ResultCode = 0
	ResultUnsuppVersion         ResultCode = 1
	ResultNotAuthorized         ResultCode = 2
	ResultMalformedRequest      ResultCode = 3
	ResultUnsuppOpcode          ResultCode = 4
	ResultUnsuppOption          ResultCode = 5
	ResultMalformedOption       ResultCode = 6
	ResultNetworkFailure        ResultCode = 7
	ResultNoResources           ResultCode = 8
	ResultUnsuppProtocol        ResultCode = 9
	ResultUserExQuota           ResultCode = 10
	ResultCannotProvideExternal ResultCode = 11
	ResultAddressMismatch       ResultCode = 12
	ResultExcessiveRemotePeers  ResultCode = 13
)

// String returns the canonical RFC 6887 result code name.
func (c ResultCode) String() string {
	switch c {
	case ResultSuccess:
		return "SUCCESS"
	case ResultUnsuppVersion:
		return "UNSUPP_VERSION"
	case ResultNotAuthorized:
		return "NOT_AUTHORIZED"
	case ResultMalformedRequest:
		return "MALFORMED_REQUEST"
	case ResultUnsuppOpcode:
		return "UNSUPP_OPCODE"
	case ResultUnsuppOption:
		return "UNSUPP_OPTION"
	case ResultMalformedOption:
		return "MALFORMED_OPTION"
	case ResultNetworkFailure:
		return "NETWORK_FAILURE"
	case ResultNoResources:
		return "NO_RESOURCES"
	case ResultUnsuppProtocol:
		return "UNSUPP_PROTOCOL"
	case ResultUserExQuota:
		return "USER_EX_QUOTA"
	case ResultCannotProvideExternal:
		return "CANNOT_PROVIDE_EXTERNAL"
	case ResultAddressMismatch:
		return "ADDRESS_MISMATCH"
	case ResultExcessiveRemotePeers:
		return "EXCESSIVE_REMOTE_PEERS"
	default:
		return fmt.Sprintf("RESULT(%d)", uint8(c))
	}
}

// OptionCode is the seven-bit PCP option code. The O bit is represented
// separately by Option.Optional.
type OptionCode uint8

const (
	OptionThirdParty    OptionCode = 1
	OptionPreferFailure OptionCode = 2
	OptionFilter        OptionCode = 3
)

// String returns the canonical option name.
func (c OptionCode) String() string {
	switch c {
	case OptionThirdParty:
		return "THIRD_PARTY"
	case OptionPreferFailure:
		return "PREFER_FAILURE"
	case OptionFilter:
		return "FILTER"
	default:
		return fmt.Sprintf("OPTION(%d)", uint8(c))
	}
}

// Address is the fixed 128-bit PCP address representation. IPv4
// addresses use IPv4-mapped IPv6 encoding (::ffff:a.b.c.d).
type Address [16]byte

// AddressFromIP converts an IPv4 or IPv6 address to PCP's 128-bit form.
func AddressFromIP(ip net.IP) Address {
	var address Address
	if ip == nil {
		return address
	}
	if ipv4 := ip.To4(); ipv4 != nil {
		address[10] = 0xff
		address[11] = 0xff
		copy(address[12:16], ipv4)
		return address
	}
	copy(address[:], ip.To16())
	return address
}

// ParseAddress parses an IP literal into PCP's 128-bit form.
func ParseAddress(text string) (Address, error) {
	ip := net.ParseIP(text)
	if ip == nil {
		return Address{}, fmt.Errorf("pcp: invalid IP address %q", text)
	}
	return AddressFromIP(ip), nil
}

// IP returns the address as a net.IP value.
func (a Address) IP() net.IP {
	return net.IP(a[:])
}

// String renders IPv4-mapped addresses as dotted IPv4 and other addresses
// as IPv6 literals.
func (a Address) String() string {
	if ipv4 := a.IP().To4(); ipv4 != nil {
		return ipv4.String()
	}
	return a.IP().String()
}

// IsIPv4Mapped reports whether the address is an IPv4-mapped IPv6 address.
func (a Address) IsIPv4Mapped() bool {
	for i := 0; i < 10; i++ {
		if a[i] != 0 {
			return false
		}
	}
	return a[10] == 0xff && a[11] == 0xff
}

// IsWildcard reports whether the address is the IPv6 unspecified address
// or the IPv4-mapped unspecified address.
func (a Address) IsWildcard() bool {
	return a == Address{} || a == AddressFromIP(net.IPv4zero)
}

// Nonce is the 96-bit Mapping Nonce selected by a PCP client.
type Nonce [12]byte

// NewNonce returns a cryptographically random Mapping Nonce.
func NewNonce() (Nonce, error) {
	var nonce Nonce
	_, err := rand.Read(nonce[:])
	return nonce, err
}

// MustNewNonce returns a random Nonce or panics if randomness is unavailable.
func MustNewNonce() Nonce {
	nonce, err := NewNonce()
	if err != nil {
		panic(err)
	}
	return nonce
}

// ParseNonce decodes a 24-character hexadecimal Mapping Nonce.
func ParseNonce(text string) (Nonce, error) {
	raw, err := hex.DecodeString(text)
	if err != nil {
		return Nonce{}, fmt.Errorf("pcp: invalid nonce hex: %w", err)
	}
	if len(raw) != len(Nonce{}) {
		return Nonce{}, fmt.Errorf("pcp: nonce must be %d bytes, got %d", len(Nonce{}), len(raw))
	}
	var nonce Nonce
	copy(nonce[:], raw)
	return nonce, nil
}

// String returns the lowercase hexadecimal representation.
func (n Nonce) String() string {
	return hex.EncodeToString(n[:])
}
