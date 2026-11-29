package bgpsec_test

import (
	"bytes"
	"net/netip"

	"formal.local/w30-06ea172fa2/bgpsec"
)

func attrHeader(flags, typeCode uint8, valueLen int) []byte {
	if flags&bgpsec.FlagExtendedLength != 0 {
		return []byte{flags, typeCode, byte(valueLen >> 8), byte(valueLen)}
	}
	return []byte{flags, typeCode, byte(valueLen)}
}

func originAttr() []byte {
	return append(attrHeader(0x40, bgpsec.AttrOrigin, 1), 0)
}

func nextHopAttr(ip string) []byte {
	addr := netip.MustParseAddr(ip).As4()
	return append(attrHeader(0x40, bgpsec.AttrNextHop, 4), addr[:]...)
}

func localPrefAttr() []byte {
	return append(attrHeader(0x40, bgpsec.AttrLocalPref, 4), 0, 0, 0, 100)
}

func asPathAttr(width int, segments ...bgpsec.ASSegment) []byte {
	var value bytes.Buffer
	for _, segment := range segments {
		value.WriteByte(byte(segment.Type))
		value.WriteByte(byte(len(segment.ASNs)))
		for _, asn := range segment.ASNs {
			if width == 2 {
				value.WriteByte(byte(asn >> 8))
				value.WriteByte(byte(asn))
			} else {
				value.WriteByte(byte(asn >> 24))
				value.WriteByte(byte(asn >> 16))
				value.WriteByte(byte(asn >> 8))
				value.WriteByte(byte(asn))
			}
		}
	}
	return append(attrHeader(0x40, bgpsec.AttrASPath, value.Len()), value.Bytes()...)
}

func as4PathAttr(segments ...bgpsec.ASSegment) []byte {
	var value bytes.Buffer
	for _, segment := range segments {
		value.WriteByte(byte(segment.Type))
		value.WriteByte(byte(len(segment.ASNs)))
		for _, asn := range segment.ASNs {
			value.WriteByte(byte(asn >> 24))
			value.WriteByte(byte(asn >> 16))
			value.WriteByte(byte(asn >> 8))
			value.WriteByte(byte(asn))
		}
	}
	return append(attrHeader(0xC0, bgpsec.AttrAS4Path, value.Len()), value.Bytes()...)
}

func communitiesAttr(values ...uint32) []byte {
	var value bytes.Buffer
	for _, community := range values {
		value.WriteByte(byte(community >> 24))
		value.WriteByte(byte(community >> 16))
		value.WriteByte(byte(community >> 8))
		value.WriteByte(byte(community))
	}
	return append(attrHeader(0xC0, bgpsec.AttrCommunities, value.Len()), value.Bytes()...)
}

func mpReachIPv6(nextHop string, prefixes ...netip.Prefix) []byte {
	nh := netip.MustParseAddr(nextHop).As16()
	var value bytes.Buffer
	value.WriteByte(0)
	value.WriteByte(2)
	value.WriteByte(1)
	value.WriteByte(16)
	value.Write(nh[:])
	value.WriteByte(0)
	for _, prefix := range prefixes {
		value.Write(bgpsec.EncodePrefix(prefix))
	}
	return append(attrHeader(0x80, bgpsec.AttrMPReachNLRI, value.Len()), value.Bytes()...)
}

func uint16Bytes(v int) []byte {
	return []byte{byte(v >> 8), byte(v)}
}

func buildUpdate(withdrawn, attrs, nlri []byte) []byte {
	body := bytes.Buffer{}
	body.Write(uint16Bytes(len(withdrawn)))
	body.Write(withdrawn)
	body.Write(uint16Bytes(len(attrs)))
	body.Write(attrs)
	body.Write(nlri)

	msg := bytes.Buffer{}
	for i := 0; i < 16; i++ {
		msg.WriteByte(0xFF)
	}
	msg.Write(uint16Bytes(19 + body.Len()))
	msg.WriteByte(2)
	msg.Write(body.Bytes())
	return msg.Bytes()
}

func mustPrefix(cidr string) netip.Prefix {
	return netip.MustParsePrefix(cidr)
}
