// Package vrrp implements the VRRPv3 (RFC 9568) wire format and the
// Initialize, Backup, and Master state machine for IPv4 and IPv6 virtual
// routers.  It uses only the Go standard library and is intended to be driven
// by a control plane that supplies packets, source addresses, and time.
package vrrp

import (
	"encoding/binary"
	"errors"
	"fmt"
	"net"
	"time"
)

const (
	// Version is the VRRP version implemented by this package.
	Version uint8 = 3
	// TypeAdvertisement is the only VRRPv3 message type.
	TypeAdvertisement uint8 = 1

	// MaxVRID is the largest Virtual Router Identifier.
	MaxVRID uint8 = 255
	// MaxAdverInterval is the largest 12-bit advertisement interval,
	// expressed in centiseconds.
	MaxAdverInterval uint16 = 0x0fff
	// DefaultAdverInterval is the RFC default advertisement interval, in
	// centiseconds.
	DefaultAdverInterval uint16 = 100

	// PriorityOwner is the priority reserved for an IP address owner.
	PriorityOwner uint8 = 255
	// PriorityRelease indicates that an Active router has relinquished
	// ownership of the virtual router.
	PriorityRelease uint8 = 0

	// IPProtocolVRRP is the IP protocol number assigned to VRRP.
	IPProtocolVRRP uint8 = 112
	// IPv6PseudoHeaderLen is the length of the RFC 8200 IPv6 pseudo-header.
	IPv6PseudoHeaderLen = 40

	// Centisecond is the unit used by the VRRPv3 advertisement interval.
	Centisecond time.Duration = 10 * time.Millisecond
)

var (
	// ErrInvalidPacket is returned when a VRRP message is malformed.
	ErrInvalidPacket = errors.New("vrrp: invalid packet")
	// ErrChecksum is returned when a VRRP checksum does not verify.
	ErrChecksum = errors.New("vrrp: checksum mismatch")
	// ErrInvalidConfig is returned when an instance configuration is invalid.
	ErrInvalidConfig = errors.New("vrrp: invalid configuration")
	// ErrVRIDMismatch is returned when a packet is delivered to the wrong
	// virtual router instance.
	ErrVRIDMismatch = errors.New("vrrp: VRID mismatch")
	// ErrNotStarted is returned when the state machine is used before Start.
	ErrNotStarted = errors.New("vrrp: instance not started")
	// ErrAlreadyStarted is returned when Start is called more than once.
	ErrAlreadyStarted = errors.New("vrrp: instance already started")
)

// IPVersion identifies the address family of a VRRP virtual router.
type IPVersion uint8

const (
	// IPv4 selects IPv4 VRRP operation.
	IPv4 IPVersion = 4
	// IPv6 selects IPv6 VRRP operation.
	IPv6 IPVersion = 6
)

func (v IPVersion) String() string {
	switch v {
	case IPv4:
		return "IPv4"
	case IPv6:
		return "IPv6"
	default:
		return fmt.Sprintf("IPVersion(%d)", uint8(v))
	}
}

// Packet is the VRRPv3 advertisement payload.  Version and Type are populated
// by Parse and are required to be 3 and 1, respectively, when a Packet is
// marshaled; zero values are treated as the VRRPv3 defaults for convenience.
//
// MaxAdverInt is the 12-bit Maximum Advertisement Interval field in
// centiseconds.  VirtualIPs contains the complete list of virtual IPv4 or
// IPv6 addresses and determines the packet length.
type Packet struct {
	Version     uint8
	Type        uint8
	VRID        uint8
	Priority    uint8
	MaxAdverInt uint16
	Checksum    uint16
	VirtualIPs  []net.IP
}

// NewAdvertisement builds a VRRPv3 advertisement with the supplied interval.
// The interval must be a positive whole number of centiseconds no greater
// than 40.95 seconds.
func NewAdvertisement(vrid, priority uint8, interval time.Duration, virtualIPs ...net.IP) (*Packet, error) {
	cs, err := Centiseconds(interval)
	if err != nil {
		return nil, err
	}
	p := &Packet{
		Version:     Version,
		Type:        TypeAdvertisement,
		VRID:        vrid,
		Priority:    priority,
		MaxAdverInt: cs,
		VirtualIPs:  cloneIPs(virtualIPs),
	}
	if err := validateAddressList(virtualIPs); err != nil {
		return nil, err
	}
	if err := validateHeaderValues(vrid, cs, len(virtualIPs)); err != nil {
		return nil, err
	}
	return p, nil
}

// NewPacket builds a VRRPv3 advertisement using a Maximum Advertisement
// Interval expressed directly in centiseconds.
func NewPacket(vrid, priority uint8, maxAdverInt uint16, virtualIPs ...net.IP) (*Packet, error) {
	if err := validateHeaderValues(vrid, maxAdverInt, len(virtualIPs)); err != nil {
		return nil, err
	}
	if err := validateAddressList(virtualIPs); err != nil {
		return nil, err
	}
	return &Packet{
		Version:     Version,
		Type:        TypeAdvertisement,
		VRID:        vrid,
		Priority:    priority,
		MaxAdverInt: maxAdverInt,
		VirtualIPs:  cloneIPs(virtualIPs),
	}, nil
}

// AdverInterval returns MaxAdverInt as a time.Duration.
func (p *Packet) AdverInterval() time.Duration {
	if p == nil {
		return 0
	}
	return time.Duration(p.MaxAdverInt) * Centisecond
}

// SetAdverInterval sets MaxAdverInt from a duration.
func (p *Packet) SetAdverInterval(interval time.Duration) error {
	cs, err := Centiseconds(interval)
	if err != nil {
		return err
	}
	p.MaxAdverInt = cs
	return nil
}

// AddrCount returns the number of virtual addresses in the packet.
func (p *Packet) AddrCount() uint8 {
	if p == nil {
		return 0
	}
	return uint8(len(p.VirtualIPs))
}

// Marshal encodes the advertisement for the requested address family.  For
// IPv4, src and dst are ignored because the RFC 9568 IPv4 checksum covers only
// the VRRP message.  For IPv6, src and dst are required and are used to
// construct the pseudo-header for the checksum.
func (p *Packet) Marshal(ipVersion IPVersion, src, dst net.IP) ([]byte, error) {
	if p == nil {
		return nil, fmt.Errorf("%w: nil packet", ErrInvalidPacket)
	}

	version, typ := p.Version, p.Type
	if version == 0 {
		version = Version
	}
	if typ == 0 {
		typ = TypeAdvertisement
	}
	if version != Version || typ != TypeAdvertisement {
		return nil, fmt.Errorf("%w: version=%d type=%d", ErrInvalidPacket, version, typ)
	}
	if err := validateHeaderValues(p.VRID, p.MaxAdverInt, len(p.VirtualIPs)); err != nil {
		return nil, err
	}
	if err := p.validateAddresses(ipVersion); err != nil {
		return nil, err
	}

	unit := 4
	if ipVersion == IPv6 {
		unit = 16
		if err := validatePseudoHeaderAddresses(src, dst); err != nil {
			return nil, err
		}
	}

	buf := make([]byte, 8+unit*len(p.VirtualIPs))
	buf[0] = version<<4 | typ
	buf[1] = p.VRID
	buf[2] = p.Priority
	buf[3] = uint8(len(p.VirtualIPs))
	binary.BigEndian.PutUint16(buf[4:6], p.MaxAdverInt&MaxAdverInterval)

	off := 8
	for _, ip := range p.VirtualIPs {
		if ipVersion == IPv4 {
			copy(buf[off:off+4], ip.To4())
		} else {
			copy(buf[off:off+16], ip.To16())
		}
		off += unit
	}

	var sum uint32
	if ipVersion == IPv6 {
		sum = sumIPv6PseudoHeader(src, dst, len(buf))
	}
	sum = addChecksumBytes(sum, buf)
	sum = foldChecksum(sum)
	computed := checksumFromSum(sum)
	binary.BigEndian.PutUint16(buf[6:8], computed)

	p.Version = version
	p.Type = typ
	p.Checksum = computed
	return buf, nil
}

// MarshalIPv4 is a convenience wrapper for Marshal(IPv4, nil, nil).
func (p *Packet) MarshalIPv4() ([]byte, error) {
	return p.Marshal(IPv4, nil, nil)
}

// MarshalIPv6 is a convenience wrapper for Marshal(IPv6, src, dst).
func (p *Packet) MarshalIPv6(src, dst net.IP) ([]byte, error) {
	return p.Marshal(IPv6, src, dst)
}

// Parse decodes and fully validates a VRRPv3 advertisement.  The packet length
// is determined by the address family and the address count field, and data
// beyond the last address is rejected.
func Parse(data []byte, ipVersion IPVersion, src, dst net.IP) (*Packet, error) {
	if len(data) < 8 {
		return nil, fmt.Errorf("%w: message shorter than 8 bytes", ErrInvalidPacket)
	}

	version := data[0] >> 4
	typ := data[0] & 0x0f
	if version != Version {
		return nil, fmt.Errorf("%w: unsupported version %d", ErrInvalidPacket, version)
	}
	if typ != TypeAdvertisement {
		return nil, fmt.Errorf("%w: unsupported type %d", ErrInvalidPacket, typ)
	}

	vrid := data[1]
	if vrid == 0 {
		return nil, fmt.Errorf("%w: VRID 0 is invalid", ErrInvalidPacket)
	}
	count := int(data[3])
	if count == 0 {
		return nil, fmt.Errorf("%w: no virtual addresses", ErrInvalidPacket)
	}
	maxAdver := binary.BigEndian.Uint16(data[4:6])
	if maxAdver&0xf000 != 0 {
		return nil, fmt.Errorf("%w: reserved advertisement interval bits are set", ErrInvalidPacket)
	}
	if maxAdver == 0 {
		return nil, fmt.Errorf("%w: advertisement interval is zero", ErrInvalidPacket)
	}

	unit := 4
	if ipVersion == IPv6 {
		unit = 16
	} else if ipVersion != IPv4 {
		return nil, fmt.Errorf("%w: unsupported address family %d", ErrInvalidPacket, uint8(ipVersion))
	}
	want := 8 + unit*count
	if len(data) != want {
		return nil, fmt.Errorf("%w: length %d, want %d", ErrInvalidPacket, len(data), want)
	}

	storedChecksum := binary.BigEndian.Uint16(data[6:8])
	var sum uint32
	if ipVersion == IPv6 {
		if err := validatePseudoHeaderAddresses(src, dst); err != nil {
			return nil, err
		}
		sum = sumIPv6PseudoHeader(src, dst, len(data))
	}
	sum = addChecksumBytes(sum, data)
	sum = foldChecksum(sum)
	if sum != 0xffff {
		return nil, fmt.Errorf("%w: stored=%#04x", ErrChecksum, storedChecksum)
	}

	ips := make([]net.IP, count)
	off := 8
	for i := range ips {
		addr := make(net.IP, unit)
		copy(addr, data[off:off+unit])
		ips[i] = addr
		off += unit
	}

	return &Packet{
		Version:     version,
		Type:        typ,
		VRID:        vrid,
		Priority:    data[2],
		MaxAdverInt: maxAdver,
		Checksum:    storedChecksum,
		VirtualIPs:  ips,
	}, nil
}

// ParseIPv4 is a convenience wrapper for Parse(data, IPv4, nil, nil).
func ParseIPv4(data []byte) (*Packet, error) {
	return Parse(data, IPv4, nil, nil)
}

// ParseIPv6 is a convenience wrapper for Parse(data, IPv6, src, dst).
func ParseIPv6(data []byte, src, dst net.IP) (*Packet, error) {
	return Parse(data, IPv6, src, dst)
}

// Centiseconds converts a duration to the 12-bit centisecond representation
// used by VRRPv3.  The duration must be a positive multiple of 10ms and must
// not exceed 4095 centiseconds.
func Centiseconds(d time.Duration) (uint16, error) {
	if d <= 0 {
		return 0, fmt.Errorf("%w: advertisement interval must be positive", ErrInvalidConfig)
	}
	if d%Centisecond != 0 {
		return 0, fmt.Errorf("%w: advertisement interval %s is not a whole number of centiseconds", ErrInvalidConfig, d)
	}
	cs := d / Centisecond
	if cs > time.Duration(MaxAdverInterval) {
		return 0, fmt.Errorf("%w: advertisement interval %s exceeds 4095 centiseconds", ErrInvalidConfig, d)
	}
	return uint16(cs), nil
}

// DurationFromCentiseconds converts a 12-bit centisecond value to a duration.
func DurationFromCentiseconds(cs uint16) time.Duration {
	return time.Duration(cs) * Centisecond
}

// IPv6PseudoHeader returns the RFC 8200 pseudo-header used by VRRPv3 IPv6
// checksums.  upperLayerLength is the length of the VRRP message.
func IPv6PseudoHeader(src, dst net.IP, upperLayerLength int) ([]byte, error) {
	if err := validatePseudoHeaderAddresses(src, dst); err != nil {
		return nil, err
	}
	if upperLayerLength < 0 {
		return nil, fmt.Errorf("%w: negative upper-layer length", ErrInvalidPacket)
	}
	b := make([]byte, IPv6PseudoHeaderLen)
	copy(b[0:16], src.To16())
	copy(b[16:32], dst.To16())
	binary.BigEndian.PutUint32(b[32:36], uint32(upperLayerLength))
	b[39] = IPProtocolVRRP
	return b, nil
}

// ChecksumIPv6 computes the VRRPv3 IPv6 checksum over the pseudo-header and
// message.  The message's checksum field must already be zero.
func ChecksumIPv6(src, dst net.IP, message []byte) (uint16, error) {
	ph, err := IPv6PseudoHeader(src, dst, len(message))
	if err != nil {
		return 0, err
	}
	sum := addChecksumBytes(0, ph)
	sum = addChecksumBytes(sum, message)
	return checksumFromSum(sum), nil
}

// ChecksumIPv4 computes the VRRPv3 IPv4 checksum.  The message's checksum
// field must already be zero.
func ChecksumIPv4(message []byte) uint16 {
	sum := addChecksumBytes(0, message)
	return checksumFromSum(sum)
}

func (p *Packet) validateAddresses(ipVersion IPVersion) error {
	if len(p.VirtualIPs) == 0 {
		return fmt.Errorf("%w: at least one virtual address is required", ErrInvalidPacket)
	}
	if len(p.VirtualIPs) > 255 {
		return fmt.Errorf("%w: too many virtual addresses", ErrInvalidPacket)
	}
	for i, ip := range p.VirtualIPs {
		if ip == nil {
			return fmt.Errorf("%w: virtual address %d is nil", ErrInvalidPacket, i)
		}
		switch ipVersion {
		case IPv4:
			if ip.To4() == nil {
				return fmt.Errorf("%w: virtual address %d is not IPv4", ErrInvalidPacket, i)
			}
		case IPv6:
			if ip.To16() == nil || ip.To4() != nil {
				return fmt.Errorf("%w: virtual address %d is not IPv6", ErrInvalidPacket, i)
			}
		default:
			return fmt.Errorf("%w: unsupported address family %d", ErrInvalidPacket, uint8(ipVersion))
		}
	}
	return nil
}

func validateAddressList(ips []net.IP) error {
	if len(ips) == 0 {
		return fmt.Errorf("%w: at least one virtual address is required", ErrInvalidPacket)
	}
	if len(ips) > 255 {
		return fmt.Errorf("%w: too many virtual addresses", ErrInvalidPacket)
	}
	seen4, seen6 := false, false
	for i, ip := range ips {
		if ip == nil {
			return fmt.Errorf("%w: virtual address %d is nil", ErrInvalidPacket, i)
		}
		if ip.To4() != nil {
			seen4 = true
		} else if ip.To16() != nil {
			seen6 = true
		} else {
			return fmt.Errorf("%w: virtual address %d has an invalid family", ErrInvalidPacket, i)
		}
	}
	if seen4 && seen6 {
		return fmt.Errorf("%w: mixed IPv4 and IPv6 virtual addresses", ErrInvalidPacket)
	}
	return nil
}

func validateHeaderValues(vrid uint8, maxAdverInt uint16, count int) error {
	if vrid == 0 {
		return fmt.Errorf("%w: VRID must be 1..255", ErrInvalidConfig)
	}
	if maxAdverInt == 0 {
		return fmt.Errorf("%w: advertisement interval must be non-zero", ErrInvalidConfig)
	}
	if maxAdverInt > MaxAdverInterval {
		return fmt.Errorf("%w: advertisement interval %d exceeds 12 bits", ErrInvalidConfig, maxAdverInt)
	}
	if count == 0 {
		return fmt.Errorf("%w: at least one virtual address is required", ErrInvalidConfig)
	}
	if count > 255 {
		return fmt.Errorf("%w: at most 255 virtual addresses are allowed", ErrInvalidConfig)
	}
	return nil
}

func validatePseudoHeaderAddresses(src, dst net.IP) error {
	if src == nil || dst == nil {
		return fmt.Errorf("%w: IPv6 pseudo-header requires source and destination", ErrInvalidPacket)
	}
	if src.To16() == nil || src.To4() != nil {
		return fmt.Errorf("%w: pseudo-header source is not IPv6", ErrInvalidPacket)
	}
	if dst.To16() == nil || dst.To4() != nil {
		return fmt.Errorf("%w: pseudo-header destination is not IPv6", ErrInvalidPacket)
	}
	return nil
}

func sumIPv6PseudoHeader(src, dst net.IP, upperLayerLength int) uint32 {
	var b [IPv6PseudoHeaderLen]byte
	copy(b[0:16], src.To16())
	copy(b[16:32], dst.To16())
	binary.BigEndian.PutUint32(b[32:36], uint32(upperLayerLength))
	b[39] = IPProtocolVRRP
	return addChecksumBytes(0, b[:])
}

func addChecksumBytes(sum uint32, data []byte) uint32 {
	for len(data) >= 2 {
		sum += uint32(binary.BigEndian.Uint16(data[:2]))
		data = data[2:]
	}
	if len(data) == 1 {
		sum += uint32(data[0]) << 8
	}
	return sum
}

func foldChecksum(sum uint32) uint32 {
	for sum>>16 != 0 {
		sum = (sum & 0xffff) + (sum >> 16)
	}
	return sum
}

func checksumFromSum(sum uint32) uint16 {
	checksum := ^uint16(foldChecksum(sum))
	if checksum == 0 {
		return 0xffff
	}
	return checksum
}

func cloneIPs(ips []net.IP) []net.IP {
	out := make([]net.IP, len(ips))
	for i, ip := range ips {
		out[i] = cloneIP(ip)
	}
	return out
}

func cloneIP(ip net.IP) net.IP {
	if ip == nil {
		return nil
	}
	return append(net.IP(nil), ip...)
}
