package gdoi

import (
	"bytes"
	"encoding/binary"
)

const (
	kdEnvelopeMagic     = "GDOIKD01"
	kdEnvelopeHeaderLen = 12
	kdEncryptAES128GCM  = 1
	kdEncryptAES256GCM  = 2
)

func parseKeyDownload(body []byte) (*KeyDownload, error) {
	if len(body) >= len(kdEnvelopeMagic) && string(body[:len(kdEnvelopeMagic)]) == kdEnvelopeMagic {
		if len(body) < kdEnvelopeHeaderLen+16 {
			return nil, wrap(ErrMalformed, "truncated protected KD payload")
		}
		return &KeyDownload{Encrypted: true, Ciphertext: append([]byte(nil), body...)}, nil
	}
	if len(body) < 4 {
		return nil, wrap(ErrMalformed, "KD payload too short")
	}
	count := int(binary.BigEndian.Uint16(body[0:2]))
	off := 4
	packets := make([]KeyPacket, 0, count)
	for i := 0; i < count; i++ {
		pk, next, ok := parseKeyPacket(body, off)
		if !ok {
			return nil, wrap(ErrMalformed, "malformed key packet %d", i)
		}
		packets = append(packets, pk)
		off = next
	}
	// Some producers pad the KD body to a four-octet boundary.
	if off < len(body) {
		pad := body[off:]
		if len(pad) > 3 || !allZero(pad) {
			return nil, wrap(ErrMalformed, "trailing octets in KD payload")
		}
	}
	return &KeyDownload{Packets: packets}, nil
}

func parseKeyPacket(data []byte, off int) (KeyPacket, int, bool) {
	if off+4 > len(data) {
		return KeyPacket{}, 0, false
	}
	typ := data[off]
	declared := int(binary.BigEndian.Uint16(data[off+2 : off+4]))
	if declared < 5 {
		return KeyPacket{}, 0, false
	}
	// RFC 3547 defines Key Packet Length as the complete key packet length.
	// A handful of older implementations excluded the four-octet key packet
	// header; accept both if the resulting packet is well formed.
	for _, end := range []int{off + declared, off + 4 + declared} {
		if end > len(data) {
			continue
		}
		fields := data[off+4 : end]
		if len(fields) < 5 {
			continue
		}
		spiLen := int(fields[0])
		if spiLen == 0 || spiLen > len(fields)-1 {
			continue
		}
		spi := append([]byte(nil), fields[1:1+spiLen]...)
		attrs, ok := parseKeyPacketAttributes(fields[1+spiLen:])
		if !ok {
			continue
		}
		return KeyPacket{Type: typ, SPI: spi, Attributes: attrs}, end, true
	}
	return KeyPacket{}, 0, false
}

func parseKeyPacketAttributes(data []byte) ([]KeyPacketAttribute, bool) {
	var out []KeyPacketAttribute
	for off := 0; off < len(data); {
		if len(data)-off < 4 {
			return nil, false
		}
		typ := binary.BigEndian.Uint16(data[off : off+2])
		n := int(binary.BigEndian.Uint16(data[off+2 : off+4]))
		if typ == 0 || n > len(data)-off-4 {
			return nil, false
		}
		out = append(out, KeyPacketAttribute{
			Type:  typ,
			Value: append([]byte(nil), data[off+4:off+4+n]...),
		})
		off += 4 + n
	}
	return out, true
}

func encodeKeyPacket(p KeyPacket) []byte {
	var body []byte
	body = append(body, byte(len(p.SPI)))
	body = append(body, p.SPI...)
	for _, a := range p.Attributes {
		var hdr [4]byte
		binary.BigEndian.PutUint16(hdr[0:2], a.Type)
		binary.BigEndian.PutUint16(hdr[2:4], uint16(len(a.Value)))
		body = append(body, hdr[:]...)
		body = append(body, a.Value...)
	}
	var hdr [4]byte
	hdr[0] = p.Type
	binary.BigEndian.PutUint16(hdr[2:4], uint16(4+len(body)))
	return append(hdr[:], body...)
}

func encodeKeyDownload(kd *KeyDownload) []byte {
	body := make([]byte, 4)
	binary.BigEndian.PutUint16(body[0:2], uint16(len(kd.Packets)))
	for _, p := range kd.Packets {
		body = append(body, encodeKeyPacket(p)...)
	}
	// The generic payload length is conventionally four-octet aligned.
	for len(body)%4 != 0 {
		body = append(body, 0)
	}
	return body
}

// NewKDPayload builds an RFC 6407 KD payload.
func NewKDPayload(kd *KeyDownload) (Payload, error) {
	if kd == nil {
		return Payload{}, wrap(ErrMalformed, "nil KD")
	}
	if kd.Encrypted {
		if len(kd.Ciphertext) == 0 {
			return Payload{}, wrap(ErrMalformed, "empty protected KD")
		}
		return Payload{Type: PayloadKD, Body: append([]byte(nil), kd.Ciphertext...)}, nil
	}
	if len(kd.Packets) > 0xffff {
		return Payload{}, wrap(ErrMalformed, "too many key packets")
	}
	return Payload{Type: PayloadKD, Body: encodeKeyDownload(kd)}, nil
}

// NewKDKeyPacket builds one key packet. algorithmKey and integrityKey may be
// nil. The SPI length is determined by the caller.
func NewKDKeyPacket(typ uint8, spi, algorithmKey, integrityKey, sourceAuthKey []byte) KeyPacket {
	p := KeyPacket{Type: typ, SPI: append([]byte(nil), spi...)}
	if algorithmKey != nil {
		p.Attributes = append(p.Attributes, KeyPacketAttribute{Type: KeyAttrAlgorithm, Value: append([]byte(nil), algorithmKey...)})
	}
	if integrityKey != nil {
		p.Attributes = append(p.Attributes, KeyPacketAttribute{Type: KeyAttrIntegrity, Value: append([]byte(nil), integrityKey...)})
	}
	if sourceAuthKey != nil {
		p.Attributes = append(p.Attributes, KeyPacketAttribute{Type: KeyAttrSourceAuth, Value: append([]byte(nil), sourceAuthKey...)})
	}
	return p
}

func allZero(b []byte) bool {
	return bytes.Equal(b, make([]byte, len(b)))
}
