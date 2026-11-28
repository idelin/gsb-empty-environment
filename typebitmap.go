package nsec3

import (
	"errors"
	"fmt"
	"sort"
	"strconv"
)

// TypeBitmap is a set of DNS RR type codes encoded using the RFC 4034
// windowed bitmap format. Values are kept sorted and unique by constructors
// and by ParseTypeBitmap.
type TypeBitmap []uint16

// ErrMalformedTypeBitmap is returned for invalid RFC 4034 Type Bit Maps.
var ErrMalformedTypeBitmap = errors.New("nsec3: malformed type bitmap")

// Common DNS RR type codes used by NSEC3 zone construction.
const (
	TypeA          uint16 = 1
	TypeNS         uint16 = 2
	TypeMD         uint16 = 3
	TypeMF         uint16 = 4
	TypeCNAME      uint16 = 5
	TypeSOA        uint16 = 6
	TypeMB         uint16 = 7
	TypeMG         uint16 = 8
	TypeMR         uint16 = 9
	TypeNULL       uint16 = 10
	TypeWKS        uint16 = 11
	TypePTR        uint16 = 12
	TypeHINFO      uint16 = 13
	TypeMINFO      uint16 = 14
	TypeMX         uint16 = 15
	TypeTXT        uint16 = 16
	TypeRP         uint16 = 17
	TypeAFSDB      uint16 = 18
	TypeSIG        uint16 = 24
	TypeKEY        uint16 = 25
	TypeAAAA       uint16 = 28
	TypeLOC        uint16 = 29
	TypeSRV        uint16 = 33
	TypeNAPTR      uint16 = 35
	TypeKX         uint16 = 36
	TypeCERT       uint16 = 37
	TypeDNAME      uint16 = 39
	TypeOPT        uint16 = 41
	TypeAPL        uint16 = 42
	TypeDS         uint16 = 43
	TypeSSHFP      uint16 = 44
	TypeIPSECKEY   uint16 = 45
	TypeRRSIG      uint16 = 46
	TypeNSEC       uint16 = 47
	TypeDNSKEY     uint16 = 48
	TypeDHCID      uint16 = 49
	TypeNSEC3      uint16 = 50
	TypeNSEC3PARAM uint16 = 51
	TypeTLSA       uint16 = 52
	TypeSMIMEA     uint16 = 53
	TypeHIP        uint16 = 55
	TypeCDS        uint16 = 59
	TypeCDNSKEY    uint16 = 60
	TypeOPENPGPKEY uint16 = 61
	TypeCSYNC      uint16 = 62
	TypeZONEMD     uint16 = 63
	TypeSVCB       uint16 = 64
	TypeHTTPS      uint16 = 65
	TypeSPF        uint16 = 99
	TypeEUI48      uint16 = 108
	TypeEUI64      uint16 = 109
	TypeTKEY       uint16 = 249
	TypeTSIG       uint16 = 250
	TypeIXFR       uint16 = 251
	TypeAXFR       uint16 = 252
	TypeMAILB      uint16 = 253
	TypeMAILA      uint16 = 254
	TypeANY        uint16 = 255
	TypeURI        uint16 = 256
	TypeCAA        uint16 = 257
	TypeAVC        uint16 = 258
	TypeDOA        uint16 = 259
	TypeAMTRELAY   uint16 = 260
	TypeRESINFO    uint16 = 261
	TypeWALLET     uint16 = 262
	TypeCLA        uint16 = 263
	TypeIPN        uint16 = 264
	TypeTA         uint16 = 32768
	TypeDLV        uint16 = 32769
)

var typeNames = map[uint16]string{
	TypeA: "A", TypeNS: "NS", TypeMD: "MD", TypeMF: "MF", TypeCNAME: "CNAME",
	TypeSOA: "SOA", TypeMB: "MB", TypeMG: "MG", TypeMR: "MR", TypeNULL: "NULL",
	TypeWKS: "WKS", TypePTR: "PTR", TypeHINFO: "HINFO", TypeMINFO: "MINFO",
	TypeMX: "MX", TypeTXT: "TXT", TypeRP: "RP", TypeAFSDB: "AFSDB",
	TypeSIG: "SIG", TypeKEY: "KEY", TypeAAAA: "AAAA", TypeLOC: "LOC",
	TypeSRV: "SRV", TypeNAPTR: "NAPTR", TypeKX: "KX", TypeCERT: "CERT",
	TypeDNAME: "DNAME", TypeOPT: "OPT", TypeAPL: "APL", TypeDS: "DS",
	TypeSSHFP: "SSHFP", TypeIPSECKEY: "IPSECKEY", TypeRRSIG: "RRSIG",
	TypeNSEC: "NSEC", TypeDNSKEY: "DNSKEY", TypeDHCID: "DHCID",
	TypeNSEC3: "NSEC3", TypeNSEC3PARAM: "NSEC3PARAM", TypeTLSA: "TLSA",
	TypeSMIMEA: "SMIMEA", TypeHIP: "HIP", TypeCDS: "CDS", TypeCDNSKEY: "CDNSKEY",
	TypeOPENPGPKEY: "OPENPGPKEY", TypeCSYNC: "CSYNC", TypeZONEMD: "ZONEMD",
	TypeSVCB: "SVCB", TypeHTTPS: "HTTPS", TypeSPF: "SPF", TypeEUI48: "EUI48",
	TypeEUI64: "EUI64", TypeTKEY: "TKEY", TypeTSIG: "TSIG", TypeIXFR: "IXFR",
	TypeAXFR: "AXFR", TypeMAILB: "MAILB", TypeMAILA: "MAILA", TypeANY: "ANY",
	TypeURI: "URI", TypeCAA: "CAA", TypeAVC: "AVC", TypeDOA: "DOA",
	TypeAMTRELAY: "AMTRELAY", TypeRESINFO: "RESINFO", TypeWALLET: "WALLET",
	TypeCLA: "CLA", TypeIPN: "IPN", TypeTA: "TA", TypeDLV: "DLV",
}

var typeValues = func() map[string]uint16 {
	m := make(map[string]uint16, len(typeNames))
	for value, name := range typeNames {
		m[name] = value
	}
	return m
}()

// TypeName returns the mnemonic for a well-known RR type, or TYPE<number>.
func TypeName(t uint16) string {
	if name, ok := typeNames[t]; ok {
		return name
	}
	return fmt.Sprintf("TYPE%d", t)
}

// ParseType parses a common mnemonic or TYPE<number> representation.
func ParseType(s string) (uint16, error) {
	upper := make([]byte, len(s))
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c >= 'a' && c <= 'z' {
			c -= 'a' - 'A'
		}
		upper[i] = c
	}
	u := string(upper)
	if value, ok := typeValues[u]; ok {
		return value, nil
	}
	if len(u) > 4 && u[:4] == "TYPE" {
		value, err := strconv.ParseUint(u[4:], 10, 16)
		if err == nil {
			return uint16(value), nil
		}
	}
	return 0, fmt.Errorf("nsec3: unknown RR type %q", s)
}

func normalizeTypes(types []uint16) TypeBitmap {
	if len(types) == 0 {
		return nil
	}
	cp := append([]uint16(nil), types...)
	sort.Slice(cp, func(i, j int) bool { return cp[i] < cp[j] })
	out := cp[:0]
	for _, t := range cp {
		if len(out) == 0 || out[len(out)-1] != t {
			out = append(out, t)
		}
	}
	return TypeBitmap(out)
}

// NewTypeBitmap constructs a canonical sorted, duplicate-free TypeBitmap.
func NewTypeBitmap(types ...uint16) TypeBitmap {
	return normalizeTypes(types)
}

// ParseTypeBitmap strictly decodes RFC 4034 Type Bit Maps. Windows must be
// strictly increasing, each bitmap must be 1..32 octets, and no bitmap may
// have a trailing zero octet.
func ParseTypeBitmap(data []byte) (TypeBitmap, error) {
	if len(data) == 0 {
		return nil, nil
	}
	if len(data) > 256*(2+32) {
		return nil, fmt.Errorf("%w: field is too long", ErrMalformedTypeBitmap)
	}

	var types TypeBitmap
	lastWindow := -1
	for pos := 0; pos < len(data); {
		if pos+2 > len(data) {
			return nil, fmt.Errorf("%w: truncated window header", ErrMalformedTypeBitmap)
		}
		window := int(data[pos])
		length := int(data[pos+1])
		pos += 2
		if window <= lastWindow {
			return nil, fmt.Errorf("%w: windows out of order or duplicated", ErrMalformedTypeBitmap)
		}
		if length == 0 || length > 32 {
			return nil, fmt.Errorf("%w: invalid bitmap length %d", ErrMalformedTypeBitmap, length)
		}
		if pos+length > len(data) {
			return nil, fmt.Errorf("%w: truncated bitmap", ErrMalformedTypeBitmap)
		}
		bitmap := data[pos : pos+length]
		pos += length
		if bitmap[length-1] == 0 {
			return nil, fmt.Errorf("%w: trailing zero octet", ErrMalformedTypeBitmap)
		}
		for octetIndex, octet := range bitmap {
			if octet == 0 {
				continue
			}
			for bit := 0; bit < 8; bit++ {
				if octet&(0x80>>bit) != 0 {
					types = append(types, uint16(window*256+octetIndex*8+bit))
				}
			}
		}
		lastWindow = window
	}
	return types, nil
}

// EncodeTypeBitmap generates canonical RFC 4034 Type Bit Maps. Duplicate type
// values are de-duplicated and types are emitted in ascending window order.
func EncodeTypeBitmap(types []uint16) ([]byte, error) {
	normalized := normalizeTypes(types)
	if len(normalized) == 0 {
		return nil, nil
	}

	var windows [256][32]byte
	var present [256]bool
	for _, t := range normalized {
		window := int(t >> 8)
		bit := int(t & 0xff)
		windows[window][bit/8] |= 0x80 >> uint(bit%8)
		present[window] = true
	}

	out := make([]byte, 0, len(normalized)+2)
	for window := 0; window < 256; window++ {
		if !present[window] {
			continue
		}
		last := 31
		for last > 0 && windows[window][last] == 0 {
			last--
		}
		length := last + 1
		out = append(out, byte(window), byte(length))
		out = append(out, windows[window][:length]...)
	}
	return out, nil
}

// Encode returns the canonical RFC 4034 wire encoding of the bitmap.
func (b TypeBitmap) Encode() ([]byte, error) {
	return EncodeTypeBitmap([]uint16(b))
}

// Has reports whether type t is present.
func (b TypeBitmap) Has(t uint16) bool {
	for _, value := range b {
		if value == t {
			return true
		}
	}
	return false
}

// Contains is an alias for Has.
func (b TypeBitmap) Contains(t uint16) bool { return b.Has(t) }

// Len returns the number of RR type codes in the bitmap.
func (b TypeBitmap) Len() int { return len(b) }

// Types returns a copy of the type codes in ascending order.
func (b TypeBitmap) Types() []uint16 {
	return append([]uint16(nil), b...)
}

// ParseTypeBitMaps is an alias for ParseTypeBitmap.
func ParseTypeBitMaps(data []byte) (TypeBitmap, error) { return ParseTypeBitmap(data) }

// EncodeTypeBitMaps is an alias for EncodeTypeBitmap.
func EncodeTypeBitMaps(types []uint16) ([]byte, error) { return EncodeTypeBitmap(types) }
