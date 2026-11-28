package mailauth

import (
	"bytes"
	"fmt"
	"strings"
)

// Canonicalization is the RFC 6376 simple or relaxed algorithm identifier.
type Canonicalization string

const (
	CanonicalizationSimple  Canonicalization = "simple"
	CanonicalizationRelaxed Canonicalization = "relaxed"
)

// ParseCanonicalization accepts only the two RFC 6376 canonicalization names.
func ParseCanonicalization(value string) (Canonicalization, error) {
	switch strings.ToLower(strings.TrimSpace(value)) {
	case string(CanonicalizationSimple):
		return CanonicalizationSimple, nil
	case string(CanonicalizationRelaxed):
		return CanonicalizationRelaxed, nil
	default:
		return "", fmt.Errorf("unsupported canonicalization %q", value)
	}
}

// CanonicalizeHeader canonicalizes one complete header field, including its
// terminating CRLF. The field bytes are never normalized beyond the selected
// RFC algorithm.
func CanonicalizeHeader(field *HeaderField, mode Canonicalization) ([]byte, error) {
	if field == nil {
		return nil, fmt.Errorf("nil header field")
	}
	if len(field.Raw) < 3 {
		return nil, fmt.Errorf("header field %q is not a complete wire field", field.Name)
	}
	switch mode {
	case CanonicalizationSimple:
		return append([]byte(nil), field.Raw...), nil
	case CanonicalizationRelaxed:
		return canonicalizeRelaxedHeaderRaw(field.RawName, field.Raw)
	default:
		return nil, fmt.Errorf("unsupported canonicalization %q", mode)
	}
}

// CanonicalizeBody returns the canonical body bytes for the selected mode.
func CanonicalizeBody(body []byte, mode Canonicalization) ([]byte, error) {
	switch mode {
	case CanonicalizationSimple:
		return canonicalizeSimpleBody(body), nil
	case CanonicalizationRelaxed:
		return canonicalizeRelaxedBody(body), nil
	default:
		return nil, fmt.Errorf("unsupported canonicalization %q", mode)
	}
}

// CanonicalizeSimpleBody implements RFC 6376 section 3.4.3.
func CanonicalizeSimpleBody(body []byte) []byte {
	return canonicalizeSimpleBody(body)
}

// CanonicalizeRelaxedBody implements RFC 6376 section 3.4.4.
func CanonicalizeRelaxedBody(body []byte) []byte {
	return canonicalizeRelaxedBody(body)
}

// CanonicalizeSimpleHeader implements RFC 6376 section 3.4.1.
func CanonicalizeSimpleHeader(field *HeaderField) []byte {
	if field == nil {
		return nil
	}
	return append([]byte(nil), field.Raw...)
}

// CanonicalizeRelaxedHeader implements RFC 6376 section 3.4.2.
func CanonicalizeRelaxedHeader(field *HeaderField) []byte {
	if field == nil {
		return nil
	}
	out, _ := canonicalizeRelaxedHeaderRaw(field.RawName, field.Raw)
	return out
}

func canonicalizeSimpleBody(body []byte) []byte {
	lines := splitBodyLines(body)
	last := len(lines)
	for last > 0 && len(lines[last-1].content) == 0 {
		last--
	}
	if last == 0 {
		return []byte("\r\n")
	}
	var out bytes.Buffer
	for i := 0; i < last; i++ {
		out.Write(lines[i].content)
		out.WriteString("\r\n")
	}
	return out.Bytes()
}

func canonicalizeRelaxedBody(body []byte) []byte {
	lines := splitBodyLines(body)
	relaxed := make([][]byte, 0, len(lines))
	for _, line := range lines {
		relaxed = append(relaxed, relaxBodyLine(line.content))
	}
	last := len(relaxed)
	for last > 0 && len(relaxed[last-1]) == 0 {
		last--
	}
	if last == 0 {
		return []byte{}
	}
	var out bytes.Buffer
	for i := 0; i < last; i++ {
		out.Write(relaxed[i])
		out.WriteString("\r\n")
	}
	return out.Bytes()
}

type bodyLine struct {
	content    []byte
	terminated bool
}

func splitBodyLines(body []byte) []bodyLine {
	lines := make([]bodyLine, 0, bytes.Count(body, []byte("\r\n"))+1)
	start := 0
	for start < len(body) {
		rel := bytes.Index(body[start:], []byte("\r\n"))
		if rel < 0 {
			lines = append(lines, bodyLine{content: body[start:]})
			break
		}
		end := start + rel
		lines = append(lines, bodyLine{content: body[start:end], terminated: true})
		start = end + 2
	}
	return lines
}

func relaxBodyLine(line []byte) []byte {
	var out bytes.Buffer
	inWSP := false
	for _, c := range line {
		if c == ' ' || c == '\t' {
			if !inWSP {
				out.WriteByte(' ')
				inWSP = true
			}
			continue
		}
		inWSP = false
		out.WriteByte(c)
	}
	return bytes.TrimRight(out.Bytes(), " \t")
}

func canonicalizeRelaxedHeaderRaw(rawName string, raw []byte) ([]byte, error) {
	colon := bytes.IndexByte(raw, ':')
	if colon <= 0 {
		return nil, fmt.Errorf("header field has no colon")
	}
	if len(raw) < colon+3 || !bytes.HasSuffix(raw, []byte("\r\n")) {
		return nil, fmt.Errorf("header field has no terminating CRLF")
	}

	value := raw[colon+1 : len(raw)-2]
	unfolded := unfoldHeaderBytes(value)
	var normalized bytes.Buffer
	inWSP := false
	for _, c := range unfolded {
		if c == ' ' || c == '\t' {
			if !inWSP {
				normalized.WriteByte(' ')
				inWSP = true
			}
			continue
		}
		inWSP = false
		normalized.WriteByte(c)
	}
	value = bytes.Trim(normalized.Bytes(), " \t")

	name := strings.ToLower(strings.TrimSpace(rawName))
	var out bytes.Buffer
	out.WriteString(name)
	out.WriteByte(':')
	out.Write(value)
	out.WriteString("\r\n")
	return out.Bytes(), nil
}

// canonicalizeSignatureHeader canonicalizes the DKIM-Signature field after
// setting the b= tag value to empty, as required by RFC 6376 section 3.7.
func canonicalizeSignatureHeader(field *HeaderField, mode Canonicalization) ([]byte, error) {
	if field == nil {
		return nil, fmt.Errorf("nil DKIM-Signature field")
	}
	raw, err := headerWithEmptyBTag(field.Raw)
	if err != nil {
		return nil, err
	}
	blank := HeaderField{
		Name:    field.Name,
		RawName: field.RawName,
		Raw:     raw,
	}
	return CanonicalizeHeader(&blank, mode)
}

func headerWithEmptyBTag(raw []byte) ([]byte, error) {
	colon := bytes.IndexByte(raw, ':')
	if colon < 0 || !bytes.HasSuffix(raw, []byte("\r\n")) {
		return nil, fmt.Errorf("malformed DKIM-Signature field")
	}
	valueEnd := len(raw) - 2
	segmentStart := colon + 1
	for i := colon + 1; i <= valueEnd; i++ {
		if i != valueEnd && raw[i] != ';' {
			continue
		}
		segment := raw[segmentStart:i]
		eq := bytes.IndexByte(segment, '=')
		if eq >= 0 {
			name := strings.ToLower(strings.Trim(string(segment[:eq]), " \t\r\n"))
			if name == "b" {
				eqAbs := segmentStart + eq
				valueStart := eqAbs + 1
				contentStart := valueStart
				for contentStart < i && isFWSByte(raw[contentStart]) {
					contentStart++
				}
				contentEnd := i
				for contentEnd > contentStart && isFWSByte(raw[contentEnd-1]) {
					contentEnd--
				}
				out := make([]byte, 0, len(raw))
				out = append(out, raw[:contentStart]...)
				out = append(out, raw[contentEnd:]...)
				return out, nil
			}
		}
		segmentStart = i + 1
	}
	return nil, fmt.Errorf("DKIM-Signature has no b= tag")
}

func isFWSByte(c byte) bool {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n'
}
