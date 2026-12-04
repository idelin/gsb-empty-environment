package ndp

import (
	"errors"
	"fmt"
	"net"
)

const (
	ICMPv6NeighborSolicitation  = 135
	ICMPv6NeighborAdvertisement = 136

	OptionSourceLinkLayerAddress uint8 = 1
	OptionTargetLinkLayerAddress uint8 = 2
)

const icmpv6NDMessageHeaderLen = 24

var (
	ErrMalformedMessage = errors.New("ndp: malformed ICMPv6 Neighbor Discovery message")
	ErrUnexpectedType   = errors.New("ndp: unexpected ICMPv6 Neighbor Discovery type")
)

// ParseNeighborSolicitation parses an ICMPv6 Neighbor Solicitation body.
// The body starts at the ICMPv6 type byte and does not include an IPv6 header
// or pseudo-header. Checksums are not verified here.
func ParseNeighborSolicitation(body []byte) (NeighborSolicitation, error) {
	if len(body) < icmpv6NDMessageHeaderLen {
		return NeighborSolicitation{}, ErrMalformedMessage
	}
	if body[0] != ICMPv6NeighborSolicitation {
		return NeighborSolicitation{}, ErrUnexpectedType
	}
	if body[1] != 0 {
		return NeighborSolicitation{}, ErrMalformedMessage
	}

	ns := NeighborSolicitation{
		Target: cloneIP(net.IP(body[8:24])),
	}
	options, err := parseNDOptions(body[icmpv6NDMessageHeaderLen:])
	if err != nil {
		return NeighborSolicitation{}, err
	}
	for _, option := range options {
		if option.Type == OptionSourceLinkLayerAddress {
			ns.SourceLinkLayerAddress = option.HardwareAddress()
			break
		}
	}
	return ns, nil
}

// MarshalNeighborSolicitation serializes an ICMPv6 NS body. The caller is
// responsible for the IPv6 pseudo-header checksum. When
// SourceLinkLayerAddress is non-nil, a Source Link-Layer Address option is
// appended.
func MarshalNeighborSolicitation(ns NeighborSolicitation) ([]byte, error) {
	target, err := ipv6Bytes(ns.Target)
	if err != nil {
		return nil, err
	}
	body := make([]byte, icmpv6NDMessageHeaderLen)
	body[0] = ICMPv6NeighborSolicitation
	copy(body[8:24], target)

	body, err = appendLinkLayerOption(body, OptionSourceLinkLayerAddress, ns.SourceLinkLayerAddress)
	if err != nil {
		return nil, err
	}
	return body, nil
}

// ParseNeighborAdvertisement parses an ICMPv6 Neighbor Advertisement body.
// The body starts at the ICMPv6 type byte and does not include an IPv6 header
// or pseudo-header. Checksums are not verified here.
func ParseNeighborAdvertisement(body []byte) (NeighborAdvertisement, error) {
	if len(body) < icmpv6NDMessageHeaderLen {
		return NeighborAdvertisement{}, ErrMalformedMessage
	}
	if body[0] != ICMPv6NeighborAdvertisement {
		return NeighborAdvertisement{}, ErrUnexpectedType
	}
	if body[1] != 0 {
		return NeighborAdvertisement{}, ErrMalformedMessage
	}

	na := NeighborAdvertisement{
		Target:    cloneIP(net.IP(body[8:24])),
		Router:    NeighborAdvertisementFlags(body[4] & 0xff).Router(),
		Solicited: NeighborAdvertisementFlags(body[4] & 0xff).Solicited(),
		Override:  NeighborAdvertisementFlags(body[4] & 0xff).Override(),
	}
	options, err := parseNDOptions(body[icmpv6NDMessageHeaderLen:])
	if err != nil {
		return NeighborAdvertisement{}, err
	}
	for _, option := range options {
		if option.Type == OptionTargetLinkLayerAddress {
			na.TargetLinkLayerAddress = option.HardwareAddress()
			break
		}
	}
	return na, nil
}

// MarshalNeighborAdvertisement serializes an ICMPv6 NA body. The caller is
// responsible for the IPv6 pseudo-header checksum. When
// TargetLinkLayerAddress is non-nil, a Target Link-Layer Address option is
// appended.
func MarshalNeighborAdvertisement(na NeighborAdvertisement) ([]byte, error) {
	target, err := ipv6Bytes(na.Target)
	if err != nil {
		return nil, err
	}
	body := make([]byte, icmpv6NDMessageHeaderLen)
	body[0] = ICMPv6NeighborAdvertisement
	body[4] = byte(na.Flags())
	copy(body[8:24], target)

	body, err = appendLinkLayerOption(body, OptionTargetLinkLayerAddress, na.TargetLinkLayerAddress)
	if err != nil {
		return nil, err
	}
	return body, nil
}

// NeighborOption is a parsed RFC 4861 option.
type NeighborOption struct {
	Type  uint8
	Value []byte
}

// HardwareAddress returns Value as a link-layer address.
func (o NeighborOption) HardwareAddress() net.HardwareAddr {
	return cloneMAC(net.HardwareAddr(o.Value))
}

func parseNDOptions(data []byte) ([]NeighborOption, error) {
	var options []NeighborOption
	for len(data) > 0 {
		if len(data) < 8 {
			return nil, ErrMalformedMessage
		}
		units := int(data[1])
		if units == 0 {
			return nil, ErrMalformedMessage
		}
		size := units * 8
		if size > len(data) {
			return nil, ErrMalformedMessage
		}
		options = append(options, NeighborOption{
			Type:  data[0],
			Value: cloneBytes(data[2:size]),
		})
		data = data[size:]
	}
	return options, nil
}

func appendLinkLayerOption(body []byte, optionType uint8, address net.HardwareAddr) ([]byte, error) {
	if address == nil {
		return body, nil
	}
	if len(address) == 0 {
		return nil, fmt.Errorf("%w: empty link-layer address", ErrMalformedMessage)
	}

	payloadLen := 2 + len(address)
	units := (payloadLen + 7) / 8
	if units > 255 {
		return nil, fmt.Errorf("%w: link-layer address option too large", ErrMalformedMessage)
	}

	start := len(body)
	body = append(body, make([]byte, units*8)...)
	body[start] = optionType
	body[start+1] = uint8(units)
	copy(body[start+2:start+2+len(address)], address)
	return body, nil
}
