package dnsupdate

import (
	"net"
)

// NewRR builds an RR with canonical name and RData.
func NewRR(name string, rtype, class uint16, ttl uint32, rdata []byte) RR {
	return RR{Name: canonicalName(name), Type: rtype, Class: class, TTL: ttl, RData: rdata}
}

// NewA builds an A record RData; ip must be a valid IPv4 literal.
func NewA(name string, class uint16, ttl uint32, ip string) (RR, error) {
	parsed := net.ParseIP(ip)
	if parsed == nil || parsed.To4() == nil {
		return RR{}, ErrWire
	}
	v4 := parsed.To4()
	return NewRR(name, TypeA, class, ttl, append([]byte(nil), v4...)), nil
}

// NewAAAA builds an AAAA record RData; ip must be a valid IPv6 literal.
func NewAAAA(name string, class uint16, ttl uint32, ip string) (RR, error) {
	parsed := net.ParseIP(ip)
	if parsed == nil || parsed.To4() != nil {
		return RR{}, ErrWire
	}
	v6 := parsed.To16()
	if v6 == nil || len(v6) != 16 {
		return RR{}, ErrWire
	}
	return NewRR(name, TypeAAAA, class, ttl, v6), nil
}

// NewNameRR builds an RR whose RData is a single domain name (NS, CNAME, PTR).
func NewNameRR(rtype uint16, name, target string, class uint16, ttl uint32) (RR, error) {
	buf, err := encodeNameRaw(nil, target)
	if err != nil {
		return RR{}, err
	}
	return NewRR(name, rtype, class, ttl, buf), nil
}

// NewNS builds an NS record.
func NewNS(name, target string, class uint16, ttl uint32) (RR, error) {
	return NewNameRR(TypeNS, name, target, class, ttl)
}

// NewCNAME builds a CNAME record.
func NewCNAME(name, target string, class uint16, ttl uint32) (RR, error) {
	return NewNameRR(TypeCNAME, name, target, class, ttl)
}

// NewPTR builds a PTR record.
func NewPTR(name, target string, class uint16, ttl uint32) (RR, error) {
	return NewNameRR(TypePTR, name, target, class, ttl)
}

// NewMX builds an MX record.
func NewMX(name, exchange string, pref uint16, class uint16, ttl uint32) (RR, error) {
	buf := []byte{byte(pref >> 8), byte(pref)}
	var err error
	if buf, err = encodeNameRaw(buf, exchange); err != nil {
		return RR{}, err
	}
	return NewRR(name, TypeMX, class, ttl, buf), nil
}

// NewSRV builds an SRV record.
func NewSRV(name, target string, priority, weight, port uint16, class uint16, ttl uint32) (RR, error) {
	buf := make([]byte, 6)
	putU16(buf[0:], priority)
	putU16(buf[2:], weight)
	putU16(buf[4:], port)
	var err error
	if buf, err = encodeNameRaw(buf, target); err != nil {
		return RR{}, err
	}
	return NewRR(name, TypeSRV, class, ttl, buf), nil
}

// NewTXT builds a TXT record from one or more character-strings. Each string
// must be at most 255 octets.
func NewTXT(name string, class uint16, ttl uint32, values ...string) (RR, error) {
	var buf []byte
	for _, v := range values {
		if len(v) > 255 {
			return RR{}, ErrWire
		}
		buf = append(buf, byte(len(v)))
		buf = append(buf, v...)
	}
	if len(buf) == 0 {
		return RR{}, ErrWire
	}
	return NewRR(name, TypeTXT, class, ttl, buf), nil
}

// NewSOA builds an SOA record.
func NewSOA(name, mname, rname string, serial, refresh, retry, expire uint32, minimum uint32, class uint16, ttl uint32) (RR, error) {
	var buf []byte
	var err error
	if buf, err = encodeNameRaw(buf, mname); err != nil {
		return RR{}, err
	}
	if buf, err = encodeNameRaw(buf, rname); err != nil {
		return RR{}, err
	}
	tail := make([]byte, 20)
	putU32(tail[0:], serial)
	putU32(tail[4:], refresh)
	putU32(tail[8:], retry)
	putU32(tail[12:], expire)
	putU32(tail[16:], minimum)
	buf = append(buf, tail...)
	return NewRR(name, TypeSOA, class, ttl, buf), nil
}

// SOARData is the parsed content of an SOA RDATA field.
type SOARData struct {
	MName   string
	RName   string
	Serial  uint32
	Refresh uint32
	Retry   uint32
	Expire  uint32
	Minimum uint32
}

// ParseSOA decodes canonical SOA RDATA.
func ParseSOA(rdata []byte) (SOARData, error) {
	var s SOARData
	mname, p, err := unpackStandaloneName(rdata, 0)
	if err != nil {
		return s, err
	}
	rname, q, err := unpackStandaloneName(rdata, p)
	if err != nil {
		return s, err
	}
	// q is the absolute end offset of the second name.
	if q+20 != len(rdata) {
		return s, ErrWire
	}
	s.MName = mname
	s.RName = rname
	s.Serial = uint32(rdata[q])<<24 | uint32(rdata[q+1])<<16 |
		uint32(rdata[q+2])<<8 | uint32(rdata[q+3])
	s.Refresh = uint32(rdata[q+4])<<24 | uint32(rdata[q+5])<<16 |
		uint32(rdata[q+6])<<8 | uint32(rdata[q+7])
	s.Retry = uint32(rdata[q+8])<<24 | uint32(rdata[q+9])<<16 |
		uint32(rdata[q+10])<<8 | uint32(rdata[q+11])
	s.Expire = uint32(rdata[q+12])<<24 | uint32(rdata[q+13])<<16 |
		uint32(rdata[q+14])<<8 | uint32(rdata[q+15])
	s.Minimum = uint32(rdata[q+16])<<24 | uint32(rdata[q+17])<<16 |
		uint32(rdata[q+18])<<8 | uint32(rdata[q+19])
	return s, nil
}

// withSOASerial returns a copy of SOA RDATA with a new serial.
func withSOASerial(rdata []byte, serial uint32) ([]byte, error) {
	s, err := ParseSOA(rdata)
	if err != nil {
		return nil, err
	}
	s.Serial = serial
	var buf []byte
	if buf, err = encodeNameRaw(buf, s.MName); err != nil {
		return nil, err
	}
	if buf, err = encodeNameRaw(buf, s.RName); err != nil {
		return nil, err
	}
	tail := make([]byte, 20)
	putU32(tail[0:], s.Serial)
	putU32(tail[4:], s.Refresh)
	putU32(tail[8:], s.Retry)
	putU32(tail[12:], s.Expire)
	putU32(tail[16:], s.Minimum)
	return append(buf, tail...), nil
}

// validateRData checks that RDATA is well formed for the engine's known
// types. Unknown types are treated as opaque and accepted.
func validateRData(rtype uint16, rdata []byte) bool {
	if len(rdata) == 0 {
		return false
	}
	switch rtype {
	case TypeA:
		return len(rdata) == 4
	case TypeAAAA:
		return len(rdata) == 16
	case TypeNS, TypeCNAME, TypePTR:
		_, n, err := unpackStandaloneName(rdata, 0)
		return err == nil && n == len(rdata)
	case TypeSOA:
		_, err := ParseSOA(rdata)
		return err == nil
	case TypeMX:
		if len(rdata) < 3 {
			return false
		}
		_, n, err := unpackStandaloneName(rdata, 2)
		return err == nil && n == len(rdata)
	case TypeSRV:
		if len(rdata) < 7 {
			return false
		}
		_, n, err := unpackStandaloneName(rdata, 6)
		return err == nil && n == len(rdata)
	case TypeTXT:
		return validateCharacterStrings(rdata) == nil
	default:
		return true
	}
}
