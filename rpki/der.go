package rpki

import (
	"bytes"
	"errors"
)

// ASN.1 universal tag numbers used by the strict DER checker.
const (
	tagBoolean         = 1
	tagInteger         = 2
	tagBitString       = 3
	tagOctetString     = 4
	tagNull            = 5
	tagOID             = 6
	tagUTF8String      = 12
	tagPrintableString = 19
	tagIA5String       = 22
	tagUTCTime         = 23
	tagGeneralizedTime = 24
	tagSequence        = 16
	tagSet             = 17
)

var (
	errTruncated            = errors.New("rpki: truncated DER encoding")
	errIndefiniteLength     = errors.New("rpki: indefinite length encoding is not valid DER")
	errNonMinimalLength     = errors.New("rpki: non-minimal DER length encoding")
	errHighTagNumber        = errors.New("rpki: high-tag-number form is not allowed")
	errTrailingBytes        = errors.New("rpki: trailing bytes after DER object")
	errConstructedPrimitive = errors.New("rpki: primitive type uses constructed encoding")
)

// strictDERWalk verifies that data is one canonical, definite-length DER TLV
// with no trailing bytes. It is a hard gate run before any lenient parsing:
// it rejects BER indefinite lengths, non-minimal length/integer encodings,
// constructed encodings of primitive universal types, non-canonical booleans
// and times, malformed bit strings and SET/SET OF contents that are not
// sorted in the DER canonical order.
func strictDERWalk(data []byte) error {
	if len(data) == 0 {
		return errTruncated
	}
	end, err := walkTLV(data, 0, len(data))
	if err != nil {
		return err
	}
	if end != len(data) {
		return errTrailingBytes
	}
	return nil
}

func walkTLV(data []byte, start, limit int) (int, error) {
	if start >= limit {
		return 0, errTruncated
	}
	identifier := data[start]
	class := identifier & 0xC0
	constructed := identifier&0x20 != 0
	tag := identifier & 0x1F
	pos := start + 1
	if tag == 0x1F {
		return 0, errHighTagNumber
	}
	if pos >= limit {
		return 0, errTruncated
	}

	lengthByte := data[pos]
	pos++
	var contentLength int
	switch {
	case lengthByte == 0x80:
		return 0, errIndefiniteLength
	case lengthByte&0x80 == 0:
		contentLength = int(lengthByte)
	default:
		numBytes := int(lengthByte & 0x7F)
		if numBytes == 0 {
			return 0, errors.New("rpki: reserved length encoding (0x81 0x00 form)")
		}
		if numBytes > 4 {
			return 0, errors.New("rpki: length field exceeds 32-bit bound")
		}
		if pos+numBytes > limit {
			return 0, errTruncated
		}
		if data[pos] == 0 {
			return 0, errNonMinimalLength
		}
		length := 0
		for i := 0; i < numBytes; i++ {
			length = length<<8 | int(data[pos+i])
		}
		if numBytes == 1 && length < 0x80 {
			return 0, errNonMinimalLength
		}
		contentLength = length
		pos += numBytes
	}

	contentStart := pos
	contentEnd := pos + contentLength
	if contentEnd < contentStart || contentEnd > limit {
		return 0, errors.New("rpki: TLV content exceeds enclosing bounds")
	}

	if constructed {
		if class == 0 && tag != tagSequence && tag != tagSet {
			return 0, errConstructedPrimitive
		}
		p := contentStart
		var elements [][]byte
		for p < contentEnd {
			elementStart := p
			next, err := walkTLV(data, p, contentEnd)
			if err != nil {
				return 0, err
			}
			if class == 0 && tag == tagSet {
				elements = append(elements, data[elementStart:next])
			}
			p = next
		}
		if p != contentEnd {
			return 0, errors.New("rpki: malformed constructed content")
		}
		for i := 1; i < len(elements); i++ {
			if bytes.Compare(elements[i-1], elements[i]) >= 0 {
				return 0, errors.New("rpki: SET/SET OF elements are not in DER canonical order")
			}
		}
		return contentEnd, nil
	}

	if class != 0 {
		// Primitive context/application/private types: no universal
		// constraints beyond the structural checks above.
		return contentEnd, nil
	}

	switch tag {
	case tagBoolean:
		if contentLength != 1 {
			return 0, errors.New("rpki: BOOLEAN must encode exactly one byte")
		}
		if value := data[contentStart]; value != 0 && value != 0xFF {
			return 0, errors.New("rpki: non-canonical BOOLEAN value")
		}
	case tagInteger:
		if contentLength == 0 {
			return 0, errors.New("rpki: INTEGER content is empty")
		}
		if contentLength > 1 {
			first, second := data[contentStart], data[contentStart+1]
			if first == 0x00 && second&0x80 == 0 {
				return 0, errors.New("rpki: non-minimal INTEGER encoding (redundant 0x00)")
			}
			if first == 0xFF && second&0x80 != 0 {
				return 0, errors.New("rpki: non-minimal INTEGER encoding (redundant 0xFF)")
			}
		}
	case tagBitString:
		if contentLength == 0 {
			return 0, errors.New("rpki: BIT STRING must contain an unused-bits byte")
		}
		unusedBits := data[contentStart]
		if unusedBits > 7 {
			return 0, errors.New("rpki: BIT STRING unused-bits count exceeds 7")
		}
		if contentLength == 1 && unusedBits != 0 {
			return 0, errors.New("rpki: zero-length BIT STRING must have zero unused bits")
		}
		if unusedBits != 0 && data[contentEnd-1]&((1<<unusedBits)-1) != 0 {
			return 0, errors.New("rpki: BIT STRING unused trailing bits are not zero")
		}
	case tagNull:
		if contentLength != 0 {
			return 0, errors.New("rpki: NULL must have zero content length")
		}
	case tagOID:
		if contentLength == 0 {
			return 0, errors.New("rpki: OID content is empty")
		}
		if data[contentEnd-1]&0x80 != 0 {
			return 0, errors.New("rpki: malformed OID (unterminated arc)")
		}
	case tagUTCTime, tagGeneralizedTime:
		if err := checkCanonicalTime(data[contentStart:contentEnd], int(tag)); err != nil {
			return 0, err
		}
	case tagOctetString, tagUTF8String, tagPrintableString, tagIA5String:
		// Primitive string/octet encodings: structural checks suffice.
	default:
		// Unknown universal primitive tags are accepted structurally;
		// callers enforce the tag sets they understand.
	}
	return contentEnd, nil
}

// checkCanonicalTime enforces the RPKI time profile: seconds must be present,
// fractional seconds and explicit offsets are forbidden, time must be Zulu.
func checkCanonicalTime(value []byte, tag int) error {
	if len(value) == 0 || value[len(value)-1] != 'Z' {
		return errors.New("rpki: time value must be Zulu (trailing Z)")
	}
	body := value[:len(value)-1]
	expectedDigits := 12 // YYMMDDHHMMSS
	if tag == tagGeneralizedTime {
		expectedDigits = 14 // YYYYMMDDHHMMSS
	}
	if len(body) != expectedDigits {
		return errors.New("rpki: time value must encode full seconds and no fractional part")
	}
	for _, c := range body {
		if c < '0' || c > '9' {
			return errors.New("rpki: malformed time value")
		}
	}
	return nil
}
