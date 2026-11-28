package rfc3161

import (
	"encoding/asn1"
	"fmt"
)

// validateDER performs a recursive, strict DER (X.690) well-formedness check.
// It rejects every BER leniency that encoding/asn1 alone does not catch:
//   - indefinite-length encodings (0x80 length octet),
//   - non-minimal length encodings (leading zero / unnecessary long form),
//   - primitive universal types encoded as constructed (BER "smuggling"),
//   - non-minimal INTEGER/BOOLEAN/OID content and trailing unconsumed bytes.
func validateDER(b []byte) error {
	if len(b) == 0 {
		return fmt.Errorf("%w: empty input", ErrInvalidDER)
	}
	end, err := scanElement(b, 0)
	if err != nil {
		return err
	}
	if end != len(b) {
		return fmt.Errorf("%w: %d unconsumed trailing byte(s) after top-level element", ErrInvalidDER, len(b)-end)
	}
	return nil
}

// scanElement parses one TLV at off and returns the offset just past it.
func scanElement(b []byte, off int) (int, error) {
	if off >= len(b) {
		return 0, fmt.Errorf("%w: truncated element at offset %d", ErrInvalidDER, off)
	}
	first := b[off]
	off++
	tagNumber := first & 0x1f
	constructed := first&0x20 != 0
	class := first & 0xc0

	if tagNumber == 0x1f {
		// High-tag-number form: one or more continuation octets.
		continuationSeen := false
		for {
			if off >= len(b) {
				return 0, fmt.Errorf("%w: truncated multi-byte tag", ErrInvalidDER)
			}
			c := b[off]
			off++
			if !continuationSeen && c == 0 {
				return 0, fmt.Errorf("%w: non-minimal high-tag-number encoding", ErrInvalidDER)
			}
			continuationSeen = true
			if c&0x80 == 0 {
				break
			}
		}
	}

	if off >= len(b) {
		return 0, fmt.Errorf("%w: missing length octet", ErrInvalidDER)
	}
	lengthByte := b[off]
	off++

	var length int
	switch {
	case lengthByte < 0x80:
		length = int(lengthByte)
	case lengthByte == 0x80:
		return 0, fmt.Errorf("%w: indefinite-length encoding is BER and forbidden by DER", ErrInvalidDER)
	default:
		n := int(lengthByte & 0x7f)
		if n > 4 {
			return 0, fmt.Errorf("%w: length occupies %d octets, maximum is 4", ErrInvalidDER, n)
		}
		if off+n > len(b) {
			return 0, fmt.Errorf("%w: truncated long-form length", ErrInvalidDER)
		}
		// A leading zero octet, or a value < 128 in long form, violates the
		// minimum-octet rule (X.690 10.1).
		if b[off] == 0 {
			return 0, fmt.Errorf("%w: non-minimal length encoding (leading zero octet)", ErrInvalidDER)
		}
		for i := 0; i < n; i++ {
			length = length<<8 | int(b[off+i])
		}
		if length < 0x80 {
			return 0, fmt.Errorf("%w: non-minimal length encoding (short form required for length %d)", ErrInvalidDER, length)
		}
		off += n
	}

	contentStart := off
	end := contentStart + length
	if end < contentStart || end > len(b) {
		return 0, fmt.Errorf("%w: element content exceeds input bounds at offset %d", ErrInvalidDER, contentStart)
	}

	if class == asn1.ClassUniversal {
		switch tagNumber {
		case asn1.TagSequence, asn1.TagSet:
			if !constructed {
				return 0, fmt.Errorf("%w: universal tag %d must use constructed encoding", ErrInvalidDER, tagNumber)
			}
		default:
			if constructed {
				return 0, fmt.Errorf("%w: primitive universal tag %d illegally encoded as constructed", ErrInvalidDER, tagNumber)
			}
		}
	}

	if constructed {
		pos := contentStart
		for pos < end {
			next, err := scanElement(b, pos)
			if err != nil {
				return 0, err
			}
			pos = next
		}
	} else if class == asn1.ClassUniversal {
		if err := checkPrimitiveContent(int(tagNumber), b[contentStart:end]); err != nil {
			return 0, err
		}
	}

	return end, nil
}

// checkPrimitiveContent enforces DER content rules for universal primitives.
func checkPrimitiveContent(tag int, content []byte) error {
	switch tag {
	case asn1.TagBoolean:
		if len(content) != 1 || (content[0] != 0x00 && content[0] != 0xff) {
			return fmt.Errorf("%w: BOOLEAN must be a single 0x00 or 0xff octet", ErrInvalidDER)
		}
	case asn1.TagInteger:
		if len(content) == 0 {
			return fmt.Errorf("%w: INTEGER content is empty", ErrInvalidDER)
		}
		if len(content) > 1 {
			if content[0] == 0x00 && content[1]&0x80 == 0 {
				return fmt.Errorf("%w: non-minimal INTEGER encoding (redundant 0x00 prefix)", ErrInvalidDER)
			}
			if content[0] == 0xff && content[1]&0x80 != 0 {
				return fmt.Errorf("%w: non-minimal INTEGER encoding (redundant 0xff prefix)", ErrInvalidDER)
			}
		}
	case asn1.TagNull:
		if len(content) != 0 {
			return fmt.Errorf("%w: NULL must have zero content octets", ErrInvalidDER)
		}
	case asn1.TagOID:
		if len(content) == 0 {
			return fmt.Errorf("%w: OBJECT IDENTIFIER content is empty", ErrInvalidDER)
		}
		// Every multi-byte arc must begin with a non-zero continuation octet.
		for _, c := range content {
			if c == 0x80 {
				return fmt.Errorf("%w: non-minimal OBJECT IDENTIFIER arc encoding", ErrInvalidDER)
			}
		}
	case asn1.TagBitString:
		if len(content) == 0 {
			return fmt.Errorf("%w: BIT STRING content is empty", ErrInvalidDER)
		}
		unused := content[0]
		if unused > 7 {
			return fmt.Errorf("%w: BIT STRING unused-bits count %d is illegal", ErrInvalidDER, unused)
		}
		if len(content) == 1 && unused != 0 {
			return fmt.Errorf("%w: BIT STRING declares unused bits without a value byte", ErrInvalidDER)
		}
		if len(content) > 1 && unused != 0 {
			mask := byte(1<<unused - 1)
			if content[len(content)-1]&mask != 0 {
				return fmt.Errorf("%w: BIT STRING unused trailing bits are not zero", ErrInvalidDER)
			}
		}
	}
	return nil
}

// unmarshalStrict runs asn1.Unmarshal and rejects any leftover bytes. The
// input has already passed validateDER, so this only guards structural use.
func unmarshalStrict(b []byte, v any) error {
	rest, err := asn1.Unmarshal(b, v)
	if err != nil {
		return fmt.Errorf("%w: %v", ErrInvalidDER, err)
	}
	if len(rest) != 0 {
		return fmt.Errorf("%w: %d trailing byte(s) inside structural element", ErrInvalidDER, len(rest))
	}
	return nil
}
