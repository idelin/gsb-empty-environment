package dnstcp

import (
	"encoding/binary"
	"errors"
	"time"
)

const (
	headerSize      = 12
	optTypeOPT      = 41 // RFC 6891 OPT meta-RR type
	optTCPKeepalive = 11 // RFC 7828 edns-tcp-keepalive option code
)

// slotKey identifies an in-flight transaction. The DNS message ID alone is
// not unique under pipelining: RFC 7766 clients may reuse IDs, so the
// first question's QName and QType are included to prevent a late or
// reordered response from being delivered to the wrong caller.
type slotKey struct {
	id    uint16
	qname string // canonical lowercase wire encoding of the first QNAME
	qtype uint16
}

// QueryID returns the DNS message identifier.
func QueryID(msg []byte) (uint16, error) {
	if len(msg) < headerSize {
		return 0, ErrShortMessage
	}
	return binary.BigEndian.Uint16(msg[0:2]), nil
}

// QuestionKey extracts the (ID, QNAME, QTYPE) triple of the first
// question. The returned QNAME is the canonical lowercase wire encoding,
// so "Example.COM." and "example.com." map to the same key.
func QuestionKey(msg []byte) (slotKey, error) {
	if len(msg) < headerSize {
		return slotKey{}, ErrShortMessage
	}
	id := binary.BigEndian.Uint16(msg[0:2])
	qd := binary.BigEndian.Uint16(msg[4:6])
	if qd == 0 {
		return slotKey{}, errors.New("dnstcp: message carries no question")
	}
	off, qname, err := readCanonicalName(msg, headerSize)
	if err != nil {
		return slotKey{}, err
	}
	if off+4 > len(msg) {
		return slotKey{}, errors.New("dnstcp: truncated question section")
	}
	qtype := binary.BigEndian.Uint16(msg[off : off+2])
	return slotKey{id: id, qname: qname, qtype: qtype}, nil
}

// readCanonicalName decodes an RFC 1035 domain name at offset start,
// following compression pointers, and returns the offset immediately
// after the name in the containing record plus a canonical lowercase
// wire-form copy of the name (no compression pointers).
func readCanonicalName(msg []byte, start int) (int, string, error) {
	var name []byte
	off := start
	jumped := false
	nextOff := start
	pointers := 0

	for {
		if off >= len(msg) {
			return 0, "", errors.New("dnstcp: truncated domain name")
		}
		labelLen := int(msg[off])
		if labelLen == 0 {
			if !jumped {
				nextOff = off + 1
			}
			name = append(name, 0)
			break
		}
		if labelLen&0xc0 == 0xc0 {
			if off+1 >= len(msg) {
				return 0, "", errors.New("dnstcp: truncated compression pointer")
			}
			ptr := int(binary.BigEndian.Uint16(msg[off:off+2])) & 0x3fff
			if !jumped {
				nextOff = off + 2
				jumped = true
			}
			pointers++
			if pointers > 127 || ptr >= off || ptr >= len(msg) {
				return 0, "", errors.New("dnstcp: invalid or looping compression pointer")
			}
			off = ptr
			continue
		}
		if labelLen&0xc0 != 0 {
			return 0, "", errors.New("dnstcp: reserved label type")
		}
		if off+1+labelLen > len(msg) {
			return 0, "", errors.New("dnstcp: truncated label")
		}
		name = append(name, byte(labelLen))
		for i := 1; i <= labelLen; i++ {
			c := msg[off+i]
			if c >= 'A' && c <= 'Z' {
				c += 'a' - 'A'
			}
			name = append(name, c)
		}
		off += 1 + labelLen
	}
	return nextOff, string(name), nil
}

// KeepaliveOption is an RFC 7828 edns-tcp-keepalive (option code 11)
// value parsed from a response.
type KeepaliveOption struct {
	// Present reports whether the option was included.
	Present bool
	// HasTimeout reports whether the 2-octet timeout field was present.
	// A bare option (HasTimeout == false) is a keepalive acknowledgement
	// with no negotiated value.
	HasTimeout bool
	// Timeout is the negotiated idle timeout in centiseconds (1/100 s).
	Timeout uint16
}

// Duration converts the timeout field to a time.Duration.
func (k KeepaliveOption) Duration() time.Duration {
	return time.Duration(k.Timeout) * 10 * time.Millisecond
}

// FindKeepalive scans the additional section for an OPT RR carrying the
// edns-tcp-keepalive option (RFC 7828). Messages without an OPT RR return
// a zero KeepaliveOption with Present == false.
func FindKeepalive(msg []byte) (KeepaliveOption, error) {
	if len(msg) < headerSize {
		return KeepaliveOption{}, ErrShortMessage
	}
	an := binary.BigEndian.Uint16(msg[6:8])
	ns := binary.BigEndian.Uint16(msg[8:10])
	ar := binary.BigEndian.Uint16(msg[10:12])

	off, err := skipQuestions(msg, int(binary.BigEndian.Uint16(msg[4:6])))
	if err != nil {
		return KeepaliveOption{}, err
	}
	answerNS := int(an + ns)
	var keepalive KeepaliveOption
	err = walkRecordsAt(msg, off, int(an+ns+ar), func(index int, rrType, rdStart, rdLen int) error {
		if index < answerNS || rrType != optTypeOPT {
			return nil
		}
		ka, ok, scanErr := scanKeepaliveOptions(msg[rdStart : rdStart+rdLen])
		if scanErr != nil {
			return scanErr
		}
		if ok {
			keepalive = ka
		}
		return nil
	})
	if err != nil {
		return KeepaliveOption{}, err
	}
	return keepalive, nil
}

// scanKeepaliveOptions walks an OPT RDATA block of (code, length, data)
// triples. The first ok return value is true when option 11 is found.
func scanKeepaliveOptions(rdata []byte) (KeepaliveOption, bool, error) {
	off := 0
	for off+4 <= len(rdata) {
		code := binary.BigEndian.Uint16(rdata[off : off+2])
		length := int(binary.BigEndian.Uint16(rdata[off+2 : off+4]))
		off += 4
		if off+length > len(rdata) {
			return KeepaliveOption{}, false, errors.New("dnstcp: truncated EDNS option")
		}
		if code == optTCPKeepalive {
			ka := KeepaliveOption{Present: true}
			switch length {
			case 0:
				return ka, true, nil
			case 2:
				ka.HasTimeout = true
				ka.Timeout = binary.BigEndian.Uint16(rdata[off : off+2])
				return ka, true, nil
			default:
				return KeepaliveOption{}, true, errors.New("dnstcp: malformed edns-tcp-keepalive option")
			}
		}
		off += length
	}
	if off != len(rdata) {
		return KeepaliveOption{}, false, errors.New("dnstcp: truncated EDNS option block")
	}
	return KeepaliveOption{}, false, nil
}

// KeepaliveOptionData builds the RDATA payload of an edns-tcp-keepalive
// option for the given duration. A zero duration produces the 4-octet
// header-only form (option code 11, length 0), meaning "no value".
func KeepaliveOptionData(d time.Duration) []byte {
	buf := make([]byte, 4, 6)
	binary.BigEndian.PutUint16(buf[0:2], optTCPKeepalive)
	if d <= 0 {
		binary.BigEndian.PutUint16(buf[2:4], 0)
		return buf
	}
	cs := uint16((d + 9*time.Millisecond) / (10 * time.Millisecond))
	binary.BigEndian.PutUint16(buf[2:4], 2)
	buf = append(buf, byte(cs>>8), byte(cs))
	return buf
}

// KeepaliveOPT builds a complete RFC 6891 OPT resource record advertising
// an edns-tcp-keepalive option. udpPayloadSize is the requestor's UDP
// payload size field; 4096 is a common choice.
func KeepaliveOPT(udpPayloadSize uint16, d time.Duration) []byte {
	opt := KeepaliveOptionData(d)
	rr := make([]byte, 0, 11+len(opt))
	rr = append(rr, 0) // root domain name
	rr = appendU16(rr, optTypeOPT)
	rr = appendU16(rr, udpPayloadSize)
	rr = append(rr, 0, 0) // extended RCODE and version
	rr = appendU16(rr, 0) // DO bit and flags
	rr = appendU16(rr, uint16(len(opt)))
	rr = append(rr, opt...)
	return rr
}

// AppendOPT appends an additional-section RR and increments the ARCOUNT
// header field in place.
func AppendOPT(msg, opt []byte) []byte {
	if len(msg) >= headerSize {
		ar := binary.BigEndian.Uint16(msg[10:12])
		binary.BigEndian.PutUint16(msg[10:12], ar+1)
	}
	return append(msg, opt...)
}

func appendU16(buf []byte, v uint16) []byte {
	return append(buf, byte(v>>8), byte(v))
}

// HasOPT reports whether the message's additional section contains an
// RFC 6891 OPT meta-RR.
func HasOPT(msg []byte) bool {
	if len(msg) < headerSize {
		return false
	}
	an := binary.BigEndian.Uint16(msg[6:8])
	ns := binary.BigEndian.Uint16(msg[8:10])
	ar := binary.BigEndian.Uint16(msg[10:12])
	off, err := skipQuestions(msg, int(binary.BigEndian.Uint16(msg[4:6])))
	if err != nil {
		return false
	}
	answerNS := int(an + ns)
	found := false
	err = walkRecordsAt(msg, off, int(an+ns+ar), func(index int, rrType, rdStart, rdLen int) error {
		if index >= answerNS && rrType == optTypeOPT {
			found = true
		}
		return nil
	})
	if err != nil {
		return false
	}
	return found
}

// walkRecords iterates over the answer, authority and additional RRs in
// message order. fn receives the record index, TYPE, and RDATA bounds.
func walkRecordsAt(msg []byte, off, count int, fn func(index, rrType, rdStart, rdLen int) error) error {
	for i := 0; i < count; i++ {
		next, _, err := readCanonicalName(msg, off)
		if err != nil {
			return err
		}
		if next+10 > len(msg) {
			return errors.New("dnstcp: truncated resource record")
		}
		rrType := binary.BigEndian.Uint16(msg[next : next+2])
		rdLen := int(binary.BigEndian.Uint16(msg[next+8 : next+10]))
		rdStart := next + 10
		if rdStart+rdLen > len(msg) {
			return errors.New("dnstcp: truncated RDATA")
		}
		if err := fn(i, int(rrType), rdStart, rdLen); err != nil {
			return err
		}
		off = rdStart + rdLen
	}
	return nil
}

// skipQuestions advances past the question section and returns the offset
// of the first resource record.
func skipQuestions(msg []byte, count int) (int, error) {
	off := headerSize
	for i := 0; i < count; i++ {
		next, _, err := readCanonicalName(msg, off)
		if err != nil {
			return 0, err
		}
		if next+4 > len(msg) {
			return 0, errors.New("dnstcp: truncated question section")
		}
		off = next + 4
	}
	return off, nil
}
