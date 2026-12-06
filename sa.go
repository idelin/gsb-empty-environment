package gdoi

import (
	"encoding/binary"
	"fmt"
)

func parseIDPayload(body []byte) (*IDPayload, error) {
	if len(body) < 5 {
		return nil, wrap(ErrMalformed, "ID payload too short")
	}
	typ := body[0]
	// RFC 6407 uses the ISAKMP ID layout: one type octet and three reserved
	// octets. A few test vectors omit the reserved octets for a four-octet
	// address; accept that compact spelling as well.
	if (typ == IDIPv4Address || typ == IDIPv4Subnet) && len(body) == 8 {
		return &IDPayload{IDType: typ, Data: append([]byte(nil), body[4:8]...)}, nil
	}
	if len(body) == 5 {
		return &IDPayload{IDType: typ, Data: append([]byte(nil), body[1:5]...)}, nil
	}
	if len(body) < 4 {
		return nil, wrap(ErrMalformed, "ID payload has no identification data")
	}
	return &IDPayload{IDType: typ, Data: append([]byte(nil), body[4:]...)}, nil
}

func encodeIDPayload(id IDPayload) []byte {
	body := make([]byte, 4+len(id.Data))
	body[0] = id.IDType
	copy(body[4:], id.Data)
	return body
}

func readTEKID(body []byte, off int) (TEKID, int, error) {
	if off+4 > len(body) {
		return TEKID{}, 0, wrap(ErrMalformed, "truncated TEK identity")
	}
	typ := body[off]
	port := binary.BigEndian.Uint16(body[off+1 : off+3])
	n := int(body[off+3])
	if off+4+n > len(body) {
		return TEKID{}, 0, wrap(ErrMalformed, "truncated TEK identity data")
	}
	id := TEKID{Type: typ, Port: port, Data: append([]byte(nil), body[off+4:off+4+n]...)}
	return id, off + 4 + n, nil
}

func encodeTEKID(id TEKID) ([]byte, error) {
	if len(id.Data) > 255 {
		return nil, fmt.Errorf("%w: TEK identity is too long", ErrMalformed)
	}
	out := make([]byte, 4+len(id.Data))
	out[0] = id.Type
	binary.BigEndian.PutUint16(out[1:3], id.Port)
	out[3] = byte(len(id.Data))
	copy(out[4:], id.Data)
	return out, nil
}

func parseSATEK(body []byte) (*SATEK, error) {
	if len(body) < 1+4+4+1+4 {
		return nil, wrap(ErrMalformed, "SA TEK payload too short")
	}
	s := &SATEK{ProtocolID: body[0]}
	var off int
	var err error
	s.Source, off, err = readTEKID(body, 1)
	if err != nil {
		return nil, err
	}
	s.Destination, off, err = readTEKID(body, off)
	if err != nil {
		return nil, err
	}
	if off+1+4 > len(body) {
		return nil, wrap(ErrMalformed, "SA TEK missing transform or SPI")
	}
	s.TransformID = body[off]
	s.SPI = binary.BigEndian.Uint32(body[off+1 : off+5])
	off += 5
	attrs, err := parseAttributes(body[off:])
	if err != nil {
		return nil, err
	}
	s.Attributes = attrs
	s.ParseSATEKAttributes()
	return s, nil
}

func parseSAKEK(body []byte) (*SAKEK, error) {
	if len(body) < 1+4+4+16 {
		return nil, wrap(ErrMalformed, "SA KEK payload too short")
	}
	s := &SAKEK{ProtocolID: body[0]}
	var off int
	var err error
	s.Source, off, err = readTEKID(body, 1)
	if err != nil {
		return nil, err
	}
	s.Destination, off, err = readTEKID(body, off)
	if err != nil {
		return nil, err
	}

	// RFC 6407's Re-key SPI is the 16-octet ISAKMP cookie pair. Older
	// captures and interoperability profiles used 4- or 8-octet SPIs, so
	// accept all three when the trailing attributes still frame exactly.
	type candidate struct {
		spiLen int
		pop    bool
	}
	candidates := []candidate{{16, true}, {16, false}, {8, true}, {8, false}, {4, true}, {4, false}}
	var lastErr error
	for _, c := range candidates {
		start := off + c.spiLen
		popLen := 0
		if c.pop {
			popLen = 4
		}
		if start+popLen > len(body) {
			continue
		}
		attrs, err := parseAttributes(body[start+popLen:])
		if err != nil {
			lastErr = err
			continue
		}
		if c.pop {
			popAlg := binary.BigEndian.Uint16(body[start : start+2])
			popBits := binary.BigEndian.Uint16(body[start+2 : start+4])
			if popAlg > uint16(SIGAlgECDSS) || (popBits != 0 && popBits < 128) {
				continue
			}
		}
		spi := body[off:start]
		copy(s.SPI[:], spi)
		if c.pop {
			s.POPAlgorithm = binary.BigEndian.Uint16(body[start : start+2])
			s.POPKeyLength = binary.BigEndian.Uint16(body[start+2 : start+4])
		}
		s.Attributes = attrs
		return s, nil
	}
	if lastErr != nil {
		return nil, lastErr
	}
	return nil, wrap(ErrMalformed, "unrecognized SA KEK layout")
}

func parseAttributes(data []byte) ([]Attribute, error) {
	if len(data) == 0 {
		return nil, nil
	}
	if attrs, ok := parseStandardAttributes(data); ok {
		return attrs, nil
	}
	if attrs, ok := parseGDOIAttributes(data); ok {
		return attrs, nil
	}
	return nil, wrap(ErrMalformed, "malformed SA attributes")
}

func parseStandardAttributes(data []byte) ([]Attribute, bool) {
	var out []Attribute
	for off := 0; off < len(data); {
		if len(data)-off < 4 {
			return nil, false
		}
		word := binary.BigEndian.Uint16(data[off : off+2])
		typ := word
		long := word&0x8000 != 0
		if long {
			typ = word & 0x7fff
		}
		if typ == 0 {
			return nil, false
		}
		var value []byte
		if long {
			n := int(binary.BigEndian.Uint16(data[off+2 : off+4]))
			if n > len(data)-off-4 {
				return nil, false
			}
			value = append([]byte(nil), data[off+4:off+4+n]...)
			off += 4 + n
		} else {
			value = append([]byte(nil), data[off+2:off+4]...)
			off += 4
		}
		out = append(out, Attribute{Type: typ, Value: value})
	}
	return out, true
}

func parseGDOIAttributes(data []byte) ([]Attribute, bool) {
	var out []Attribute
	for off := 0; off < len(data); {
		if len(data)-off < 4 {
			return nil, false
		}
		typ := binary.BigEndian.Uint16(data[off : off+2])
		n := int(binary.BigEndian.Uint16(data[off+2 : off+4]))
		if typ == 0 || n > len(data)-off-4 {
			return nil, false
		}
		out = append(out, Attribute{Type: typ, Value: append([]byte(nil), data[off+4:off+4+n]...)})
		off += 4 + n
	}
	return out, true
}

func encodeAttributes(attrs []Attribute) []byte {
	var out []byte
	for _, a := range attrs {
		if len(a.Value) == 2 {
			var hdr [4]byte
			binary.BigEndian.PutUint16(hdr[0:2], a.Type)
			copy(hdr[2:4], a.Value)
			out = append(out, hdr[:]...)
			continue
		}
		var hdr [4]byte
		binary.BigEndian.PutUint16(hdr[0:2], a.Type|0x8000)
		binary.BigEndian.PutUint16(hdr[2:4], uint16(len(a.Value)))
		out = append(out, hdr[:]...)
		out = append(out, a.Value...)
	}
	return out
}

func encodeSATEK(s *SATEK) ([]byte, error) {
	var out []byte
	out = append(out, s.ProtocolID)
	src, err := encodeTEKID(s.Source)
	if err != nil {
		return nil, err
	}
	dst, err := encodeTEKID(s.Destination)
	if err != nil {
		return nil, err
	}
	out = append(out, src...)
	out = append(out, dst...)
	out = append(out, s.TransformID)
	var spi [4]byte
	binary.BigEndian.PutUint32(spi[:], s.SPI)
	out = append(out, spi[:]...)
	out = append(out, encodeAttributes(s.Attributes)...)
	return out, nil
}

func encodeSAKEK(s *SAKEK) ([]byte, error) {
	var out []byte
	out = append(out, s.ProtocolID)
	src, err := encodeTEKID(s.Source)
	if err != nil {
		return nil, err
	}
	dst, err := encodeTEKID(s.Destination)
	if err != nil {
		return nil, err
	}
	out = append(out, src...)
	out = append(out, dst...)
	out = append(out, s.SPI[:]...)
	var pop [4]byte
	binary.BigEndian.PutUint16(pop[0:2], s.POPAlgorithm)
	binary.BigEndian.PutUint16(pop[2:4], s.POPKeyLength)
	out = append(out, pop[:]...)
	out = append(out, encodeAttributes(s.Attributes)...)
	return out, nil
}

// NewSATEKPayload builds an SA TEK payload from its structured fields.
func NewSATEKPayload(s *SATEK) (Payload, error) {
	body, err := encodeSATEK(s)
	if err != nil {
		return Payload{}, err
	}
	return Payload{Type: PayloadSAT, Body: body}, nil
}

// NewSAKEKPayload builds an SA KEK payload from its structured fields.
func NewSAKEKPayload(s *SAKEK) (Payload, error) {
	body, err := encodeSAKEK(s)
	if err != nil {
		return Payload{}, err
	}
	return Payload{Type: PayloadSAK, Body: body}, nil
}

// EqualGroup reports whether the identity carries the same identification as
// the group.
func (id TEKID) EqualGroup(g GroupID) bool {
	return id.Type == g.Type && len(id.Data) == len(g.Data) && string(id.Data) == string(g.Data)
}
