package dnsmsg

import (
	"bytes"
	"fmt"
	"net"
	"strconv"
	"strings"
)

func (r *A) pack(w *wireWriter) error {
	w.writeBytes(r.IP[:])
	return nil
}

func (r *A) String() string { return net.IP(r.IP[:]).String() }

func (r *AAAA) pack(w *wireWriter) error {
	w.writeBytes(r.IP[:])
	return nil
}

func (r *AAAA) String() string { return net.IP(r.IP[:]).String() }

func (r *CNAME) pack(w *wireWriter) error { return w.writeName(r.Target) }
func (r *CNAME) String() string           { return r.Target }

func (r *NS) pack(w *wireWriter) error { return w.writeName(r.Target) }
func (r *NS) String() string           { return r.Target }

func (r *PTR) pack(w *wireWriter) error { return w.writeName(r.Target) }
func (r *PTR) String() string           { return r.Target }

func (r *MX) pack(w *wireWriter) error {
	w.writeUint16(r.Priority)
	return w.writeName(r.Target)
}

func (r *MX) String() string { return strconv.Itoa(int(r.Priority)) + " " + r.Target }

func (r *SOA) pack(w *wireWriter) error {
	if err := w.writeName(r.NS); err != nil {
		return err
	}
	if err := w.writeName(r.Mbox); err != nil {
		return err
	}
	w.writeUint32(r.Serial)
	w.writeUint32(r.Refresh)
	w.writeUint32(r.Retry)
	w.writeUint32(r.Expire)
	w.writeUint32(r.Minimum)
	return nil
}

func (r *SOA) String() string {
	return strings.Join([]string{r.NS, r.Mbox,
		strconv.FormatUint(uint64(r.Serial), 10),
		strconv.FormatUint(uint64(r.Refresh), 10),
		strconv.FormatUint(uint64(r.Retry), 10),
		strconv.FormatUint(uint64(r.Expire), 10),
		strconv.FormatUint(uint64(r.Minimum), 10)}, " ")
}

func (r *TXT) pack(w *wireWriter) error {
	for _, chunk := range r.Values {
		if len(chunk) > 255 {
			return ErrRDataLength
		}
		w.writeByte(byte(len(chunk)))
		w.writeBytes(chunk)
	}
	return nil
}

func (r *TXT) String() string {
	parts := make([]string, len(r.Values))
	for i, v := range r.Values {
		parts[i] = strconv.Quote(string(v))
	}
	return strings.Join(parts, " ")
}

func (r *SRV) pack(w *wireWriter) error {
	w.writeUint16(r.Priority)
	w.writeUint16(r.Weight)
	w.writeUint16(r.Port)
	return w.writeName(r.Target)
}

func (r *SRV) String() string {
	return fmt.Sprintf("%d %d %d %s", r.Priority, r.Weight, r.Port, r.Target)
}

func (r *Raw) pack(w *wireWriter) error {
	w.writeBytes(r.Bytes)
	return nil
}

func (r *Raw) String() string { return fmt.Sprintf("<%d bytes>", len(r.Bytes)) }

// parseRData decodes rdata of length rdlen at offset off.
func parseRData(msg []byte, off int, rdlen int, typ Type) (RData, error) {
	end := off + rdlen
	if end > len(msg) {
		return nil, ErrTruncated
	}
	chunk := msg[off:end]

	switch typ {
	case TypeA:
		if rdlen != 4 {
			return nil, ErrBadAddressLength
		}
		var ip [4]byte
		copy(ip[:], chunk)
		return &A{IP: ip}, nil

	case TypeAAAA:
		if rdlen != 16 {
			return nil, ErrBadAddressLength
		}
		var ip [16]byte
		copy(ip[:], chunk)
		return &AAAA{IP: ip}, nil

	case TypeCNAME, TypeNS, TypePTR:
		name, consumed, err := parseName(msg, off)
		if err != nil {
			return nil, err
		}
		if consumed != end {
			return nil, ErrRDataLength
		}
		switch typ {
		case TypeCNAME:
			return &CNAME{Target: name}, nil
		case TypeNS:
			return &NS{Target: name}, nil
		default:
			return &PTR{Target: name}, nil
		}

	case TypeSOA:
		ns, c1, err := parseName(msg, off)
		if err != nil {
			return nil, err
		}
		mbox, c2, err := parseName(msg, c1)
		if err != nil {
			return nil, err
		}
		if c2+20 != end {
			return nil, ErrRDataLength
		}
		return &SOA{
			NS:      ns,
			Mbox:    mbox,
			Serial:  uint32(msg[c2])<<24 | uint32(msg[c2+1])<<16 | uint32(msg[c2+2])<<8 | uint32(msg[c2+3]),
			Refresh: uint32(msg[c2+4])<<24 | uint32(msg[c2+5])<<16 | uint32(msg[c2+6])<<8 | uint32(msg[c2+7]),
			Retry:   uint32(msg[c2+8])<<24 | uint32(msg[c2+9])<<16 | uint32(msg[c2+10])<<8 | uint32(msg[c2+11]),
			Expire:  uint32(msg[c2+12])<<24 | uint32(msg[c2+13])<<16 | uint32(msg[c2+14])<<8 | uint32(msg[c2+15]),
			Minimum: uint32(msg[c2+16])<<24 | uint32(msg[c2+17])<<16 | uint32(msg[c2+18])<<8 | uint32(msg[c2+19]),
		}, nil

	case TypeMX:
		if rdlen < 3 {
			return nil, ErrRDataLength
		}
		name, consumed, err := parseName(msg, off+2)
		if err != nil {
			return nil, err
		}
		if consumed != end {
			return nil, ErrRDataLength
		}
		return &MX{Priority: uint16(chunk[0])<<8 | uint16(chunk[1]), Target: name}, nil

	case TypeTXT:
		values := make([][]byte, 0)
		p := off
		for p < end {
			l := int(msg[p])
			p++
			if p+l > end {
				return nil, ErrRDataLength
			}
			part := make([]byte, l)
			copy(part, msg[p:p+l])
			values = append(values, part)
			p += l
		}
		return &TXT{Values: values}, nil

	case TypeSRV:
		if rdlen < 7 {
			return nil, ErrRDataLength
		}
		target, consumed, err := parseName(msg, off+6)
		if err != nil {
			return nil, err
		}
		if consumed != end {
			return nil, ErrRDataLength
		}
		return &SRV{
			Priority: uint16(chunk[0])<<8 | uint16(chunk[1]),
			Weight:   uint16(chunk[2])<<8 | uint16(chunk[3]),
			Port:     uint16(chunk[4])<<8 | uint16(chunk[5]),
			Target:   target,
		}, nil

	default:
		raw := make([]byte, rdlen)
		copy(raw, chunk)
		return &Raw{Bytes: raw}, nil
	}
}

// rdataEqual compares two rdata values structurally.
func rdataEqual(a, b RData) bool {
	if a == nil || b == nil {
		return a == b
	}
	var wa, wb wireWriter
	if err := a.pack(&wa); err != nil {
		return false
	}
	if err := b.pack(&wb); err != nil {
		return false
	}
	return bytes.Equal(wa.buf, wb.buf)
}
