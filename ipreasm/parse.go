package ipreasm

import (
	"encoding/binary"
	"errors"
	"net/netip"
)

// Parse errors for malformed wire packets.
var (
	ErrShortPacket   = errors.New("ipreasm: packet shorter than required header")
	ErrBadIPVersion  = errors.New("ipreasm: unexpected IP version")
	ErrTruncated     = errors.New("ipreasm: packet truncated relative to its declared length")
	ErrNotFragmented = errors.New("ipreasm: packet is not fragmented")
	ErrBadNextHeader = errors.New("ipreasm: unsupported or malformed extension header chain")
)

// ParseIPv4 decodes an IPv4 packet into a Fragment. Unfragmented packets are
// returned with Offset 0, MoreFragments false and the full L4 payload, so the
// engine completes them on the first call. HeaderLen is populated so the
// engine enforces the header-inclusive 65535 byte bound.
func ParseIPv4(packet []byte) (Fragment, error) {
	if len(packet) < 20 {
		return Fragment{}, ErrShortPacket
	}
	if packet[0]>>4 != 4 {
		return Fragment{}, ErrBadIPVersion
	}
	ihl := int(packet[0]&0x0f) * 4
	if ihl < 20 || len(packet) < ihl {
		return Fragment{}, ErrShortPacket
	}
	totalLen := int(binary.BigEndian.Uint16(packet[2:4]))
	if totalLen > len(packet) {
		return Fragment{}, ErrTruncated
	}
	payload := packet[ihl:totalLen]

	fragWord := binary.BigEndian.Uint16(packet[6:8])
	more := fragWord&0x2000 != 0
	offset := int(fragWord&0x1fff) * 8

	var src4, dst4 [4]byte
	copy(src4[:], packet[12:16])
	copy(dst4[:], packet[16:20])
	src := netip.AddrFrom4(src4)
	dst := netip.AddrFrom4(dst4)
	id := binary.BigEndian.Uint16(packet[4:6])

	return Fragment{
		Key: Key{
			Family:   IPv4,
			Src:      src,
			Dst:      dst,
			Protocol: packet[9],
			ID:       uint32(id),
		},
		Offset:        offset,
		MoreFragments: more,
		Payload:       append([]byte(nil), payload...),
		HeaderLen:     ihl,
	}, nil
}

// fragmentHeaderNext is the IPv6 Next Header value for the Fragment Header.
const fragmentHeaderNext = 44

// ParseIPv6 walks the IPv6 extension header chain and decodes the Fragment
// Header (Next Header 44) into a Fragment. The returned Key uses the RFC 8200
// triple (SrcIP, DstIP, FragmentID); the upper-layer protocol is exposed via
// Fragment.NextHeader. Jumbograms (payload length 0) are treated as bounded by
// the supplied slice length.
func ParseIPv6(packet []byte) (Fragment, error) {
	if len(packet) < 40 {
		return Fragment{}, ErrShortPacket
	}
	if packet[0]>>4 != 6 {
		return Fragment{}, ErrBadIPVersion
	}
	payloadLen := int(binary.BigEndian.Uint16(packet[4:6]))
	payloadStart := 40
	payloadEnd := payloadStart + payloadLen
	if payloadLen == 0 {
		payloadEnd = len(packet)
	}
	if payloadEnd > len(packet) {
		return Fragment{}, ErrTruncated
	}

	var src16, dst16 [16]byte
	copy(src16[:], packet[8:24])
	copy(dst16[:], packet[24:40])
	src := netip.AddrFrom16(src16)
	dst := netip.AddrFrom16(dst16)

	next := packet[6]
	cursor := payloadStart
	for {
		if next != fragmentHeaderNext {
			nh, advance, ok := skipExtHeader(next, packet, cursor, payloadEnd)
			if !ok {
				return Fragment{}, ErrBadNextHeader
			}
			next = nh
			cursor += advance
			if cursor > payloadEnd {
				return Fragment{}, ErrTruncated
			}
			continue
		}
		if cursor+8 > payloadEnd {
			return Fragment{}, ErrShortPacket
		}
		hdr := packet[cursor : cursor+8]
		upperProto := hdr[0]
		fragWord := binary.BigEndian.Uint16(hdr[2:4])
		more := fragWord&0x0001 != 0
		offset := int(fragWord>>3) * 8
		id := binary.BigEndian.Uint32(hdr[4:8])
		payload := packet[cursor+8 : payloadEnd]

		return Fragment{
			Key: Key{
				Family: IPv6,
				Src:    src,
				Dst:    dst,
				ID:     id,
			},
			Offset:        offset,
			MoreFragments: more,
			Payload:       append([]byte(nil), payload...),
			NextHeader:    upperProto,
		}, nil
	}
}

// skipExtHeader returns the following Next Header value, the full length of the
// current extension header in bytes, and whether parsing succeeded. Only
// extension headers with the standard fixed length encoding are followed;
// unknown types terminate the walk safely.
func skipExtHeader(next uint8, packet []byte, cursor, payloadEnd int) (uint8, int, bool) {
	switch next {
	case 0, 43, 60: // Hop-by-Hop, Routing, Destination Options
		if cursor+2 > payloadEnd {
			return 0, 0, false
		}
		hdrLen := int(packet[cursor+1])*8 + 8
		return packet[cursor], hdrLen, true
	case 51: // AH: Payload Len is in 4-byte units minus 2
		if cursor+2 > payloadEnd {
			return 0, 0, false
		}
		hdrLen := (int(packet[cursor+1]) + 2) * 4
		return packet[cursor], hdrLen, true
	default:
		return 0, 0, false
	}
}
