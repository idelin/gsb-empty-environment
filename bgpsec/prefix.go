package bgpsec

import (
	"errors"
	"net/netip"
)

// decodePrefix decodes one NLRI prefix as defined by RFC 4271 section 4.3 /
// RFC 4760: a one-octet prefix length in bits followed by ceil(bits/8)
// prefix bytes. isV6 selects 128-bit (IPv6) instead of 32-bit (IPv4)
// addressing. It returns the masked prefix and the number of bytes consumed.
func decodePrefix(buf []byte, isV6 bool) (netip.Prefix, int, error) {
	if len(buf) < 1 {
		return netip.Prefix{}, 0, ErrTruncatedMessage
	}
	bits := int(buf[0])
	maxBits, addrLen := 32, 4
	if isV6 {
		maxBits, addrLen = 128, 16
	}
	if bits > maxBits {
		return netip.Prefix{}, 0, ErrBadPrefix
	}
	byteLen := (bits + 7) / 8
	total := 1 + byteLen
	if len(buf) < total {
		return netip.Prefix{}, 0, ErrTruncatedMessage
	}
	addrBytes := make([]byte, addrLen)
	copy(addrBytes, buf[1:1+byteLen])
	addr, ok := netip.AddrFromSlice(addrBytes)
	if !ok {
		return netip.Prefix{}, 0, ErrBadPrefix
	}
	prefix, err := addr.Prefix(bits)
	if err != nil {
		return netip.Prefix{}, 0, errors.Join(ErrBadPrefix, err)
	}
	return prefix.Masked(), total, nil
}

// decodePrefixList decodes a length-prefixed NLRI area and requires the whole
// area to be consumed.
func decodePrefixList(buf []byte, isV6 bool) ([]netip.Prefix, int, error) {
	var out []netip.Prefix
	pos := 0
	for pos < len(buf) {
		prefix, n, err := decodePrefix(buf[pos:], isV6)
		if err != nil {
			return nil, pos, err
		}
		out = append(out, prefix)
		pos += n
	}
	return out, pos, nil
}

// EncodePrefix serializes a prefix in BGP NLRI wire format. It is provided so
// that embedded policy engines can build UPDATE messages or test fixtures
// without pulling in third-party libraries.
func EncodePrefix(prefix netip.Prefix) []byte {
	prefix = prefix.Masked()
	bits := prefix.Bits()
	byteLen := (bits + 7) / 8
	out := make([]byte, 0, 1+byteLen)
	out = append(out, byte(bits))
	raw := prefix.Addr().AsSlice()
	out = append(out, raw[:byteLen]...)
	return out
}
