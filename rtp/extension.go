package rtp

import "fmt"

// DecodeOneByteExtensions parses RFC 8285 section 4.2 one-byte header
// extension elements (profile 0xBEDE).
//
//	byte:  [ ID (4 bits) | len-1 (4 bits) ] followed by len data bytes
//	0x00 is a single padding octet. IDs 0 and 15 are reserved and rejected.
func DecodeOneByteExtensions(b []byte) ([]Extension, error) {
	var out []Extension
	for i := 0; i < len(b); {
		if b[i] == 0x00 {
			i++ // padding octet
			continue
		}
		id := b[i] >> 4
		if id == 0 || id == 0x0f {
			return nil, fmt.Errorf("%w: one-byte id %d at offset %d", ErrBadExtensionID, id, i)
		}
		length := int(b[i]&0x0f) + 1
		if i+1+length > len(b) {
			return nil, fmt.Errorf("%w: one-byte element id=%d at %d needs %d bytes", ErrExtensionShort, id, i, length)
		}
		out = append(out, Extension{ID: id, Data: b[i+1 : i+1+length]})
		i += 1 + length
	}
	return out, nil
}

// EncodeOneByteExtensions encodes elements in the RFC 8285 one-byte format.
// Each element must use ID 1..14 and carry 1..16 data bytes. The returned
// bytes are the packed elements; the RTP layer adds 32-bit alignment padding.
func EncodeOneByteExtensions(elements []Extension) ([]byte, error) {
	var out []byte
	for _, e := range elements {
		if e.ID < 1 || e.ID > 14 {
			return nil, fmt.Errorf("%w: one-byte id %d must be in 1..14", ErrBadExtensionID, e.ID)
		}
		if len(e.Data) < 1 || len(e.Data) > 16 {
			return nil, fmt.Errorf("rtp: one-byte element id=%d data length %d must be 1..16", e.ID, len(e.Data))
		}
		out = append(out, byte(e.ID)<<4|byte(len(e.Data)-1))
		out = append(out, e.Data...)
	}
	return out, nil
}

// DecodeTwoByteExtensions parses RFC 8285 section 4.3 two-byte header
// extension elements (profile 0x1000).
//
//	byte 0: ID (8 bits); byte 1: length (8 bits); then length data bytes
//	0x00 is a padding octet; ID 255 is reserved and rejected.
func DecodeTwoByteExtensions(b []byte) ([]Extension, error) {
	var out []Extension
	for i := 0; i < len(b); {
		if b[i] == 0x00 {
			i++ // padding octet
			continue
		}
		id := b[i]
		if id == 0xff {
			return nil, fmt.Errorf("%w: two-byte id 255 at offset %d", ErrBadExtensionID, i)
		}
		if i+2 > len(b) {
			return nil, fmt.Errorf("%w: two-byte element header truncated at %d", ErrExtensionShort, i)
		}
		length := int(b[i+1])
		if i+2+length > len(b) {
			return nil, fmt.Errorf("%w: two-byte element id=%d at %d needs %d bytes", ErrExtensionShort, id, i, length)
		}
		out = append(out, Extension{ID: id, Data: b[i+2 : i+2+length]})
		i += 2 + length
	}
	return out, nil
}

// EncodeTwoByteExtensions encodes elements in the RFC 8285 two-byte format.
// Each element must use ID 1..254 and carry at most 255 data bytes.
func EncodeTwoByteExtensions(elements []Extension) ([]byte, error) {
	var out []byte
	for _, e := range elements {
		if e.ID == 0 || e.ID == 0xff {
			return nil, fmt.Errorf("%w: two-byte id %d must be in 1..254", ErrBadExtensionID, e.ID)
		}
		if len(e.Data) > 255 {
			return nil, fmt.Errorf("rtp: two-byte element id=%d data length %d exceeds 255", e.ID, len(e.Data))
		}
		out = append(out, e.ID, byte(len(e.Data)))
		out = append(out, e.Data...)
	}
	return out, nil
}
