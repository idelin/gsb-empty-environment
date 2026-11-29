package ikev2

import "encoding/binary"

// Notify is a decoded N (Notify) payload body (RFC 7296 3.10).
type Notify struct {
	Type uint16
	SPI  []byte
	Data []byte
}

// ParseNotify decodes a Notify payload body.
func ParseNotify(body []byte) (Notify, error) {
	if len(body) < 4 {
		return Notify{}, ErrPayloadTruncated
	}
	spiSize := int(binary.BigEndian.Uint16(body[0:2]))
	n := Notify{Type: binary.BigEndian.Uint16(body[2:4])}
	if 4+spiSize > len(body) {
		return Notify{}, ErrPayloadTruncated
	}
	n.SPI = append([]byte(nil), body[4:4+spiSize]...)
	n.Data = append([]byte(nil), body[4+spiSize:]...)
	return n, nil
}

// EncodeNotify serializes a Notify payload body (SPI size is derived from spi).
func EncodeNotify(typ uint16, spi, data []byte) []byte {
	buf := make([]byte, 0, 4+len(spi)+len(data))
	var sizeBuf [2]byte
	binary.BigEndian.PutUint16(sizeBuf[:], uint16(len(spi)))
	buf = append(buf, sizeBuf[:]...)
	binary.BigEndian.PutUint16(sizeBuf[:], typ)
	buf = append(buf, sizeBuf[:]...)
	buf = append(buf, spi...)
	return append(buf, data...)
}

// FindNotify returns the first Notify payload carrying the given notify type.
func (m *Message) FindNotify(typ uint16) (Notify, bool) {
	for _, p := range m.Payloads {
		if p.Type != PayloadNotify {
			continue
		}
		n, err := ParseNotify(p.Body)
		if err != nil {
			continue
		}
		if n.Type == typ {
			return n, true
		}
	}
	return Notify{}, false
}
