package bmp

import "encoding/binary"

// be aliases the big-endian byte order used everywhere in BMP/BGP.
var be = binary.BigEndian

// TLV is a generic Type-Length-Value element used by initiation, termination
// and peer-up messages. Length counts only the value octets.
type TLV struct {
	Type  uint16
	Value []byte
}

func decodeTLVs(b []byte) ([]TLV, error) {
	var out []TLV
	for len(b) > 0 {
		if len(b) < 4 {
			return nil, ErrInvalidTLV
		}
		t := be.Uint16(b[0:2])
		l := be.Uint16(b[2:4])
		b = b[4:]
		if int(l) > len(b) {
			return nil, ErrInvalidTLV
		}
		v := make([]byte, l)
		copy(v, b[:l])
		out = append(out, TLV{Type: t, Value: v})
		b = b[l:]
	}
	return out, nil
}

func encodeTLVs(buf []byte, tlvs []TLV) int {
	off := 0
	for _, tlv := range tlvs {
		be.PutUint16(buf[off:], tlv.Type)
		be.PutUint16(buf[off+2:], uint16(len(tlv.Value)))
		copy(buf[off+4:], tlv.Value)
		off += 4 + len(tlv.Value)
	}
	return off
}

func tlvEncodedLen(tlvs []TLV) int {
	n := 0
	for _, tlv := range tlvs {
		n += 4 + len(tlv.Value)
	}
	return n
}
