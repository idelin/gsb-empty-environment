// Package httpsig implements importable RFC 9421 HTTP Message Signatures
// verification and bounded anti-replay for Go gateway hosts.
//
// The package parses the RFC 8941 Structured Fields dictionaries carried in
// the Signature-Input and Signature headers, reconstructs the signature base
// in the exact order mandated by RFC 9421 section 2.3, and delegates key
// directory lookup and cryptographic verification to caller-supplied
// callbacks. It depends only on the Go standard library.
package httpsig

import (
	"encoding/base64"
	"fmt"
	"strconv"
	"strings"
)

// SFToken is an RFC 8941 Token bare item.
type SFToken string

// SFParam is a single Structured Fields parameter. A Boolean true parameter
// is serialized in parameter position without an explicit value (for example
// ";req"), matching the RFC 8941 canonical serialization.
type SFParam struct {
	Key   string
	Value any // string | int64 | float64 | bool | []byte | SFToken
}

// SFItem is an RFC 8941 bare item together with its ordered parameters.
type SFItem struct {
	Value  any
	Params []SFParam
}

// SFInnerList is an RFC 8941 inner list together with its parameters. In a
// Signature-Input dictionary member the inner list holds the covered
// component identifiers and the parameters hold the signature parameters
// (created, expires, keyid, alg, nonce, tag, ...).
type SFInnerList struct {
	Items  []SFItem
	Params []SFParam
}

// SFMember is one Dictionary member: a key bound to either an item or an
// inner list (both carrying their own parameters).
type SFMember struct {
	Key   string
	Item  *SFItem
	Inner *SFInnerList
}

// SFDictionary is an ordered RFC 8941 Dictionary. Members retain wire order
// so that label selection and diagnostics are deterministic.
type SFDictionary struct {
	Members []SFMember
	byKey   map[string]int
}

// Get returns the dictionary member with the given key.
func (d *SFDictionary) Get(key string) (SFMember, bool) {
	if d == nil || d.byKey == nil {
		return SFMember{}, false
	}
	if idx, ok := d.byKey[key]; ok {
		return d.Members[idx], true
	}
	return SFMember{}, false
}

// ParamValue returns the last value stored for key among params.
func ParamValue(params []SFParam, key string) (any, bool) {
	for i := len(params) - 1; i >= 0; i-- {
		if params[i].Key == key {
			return params[i].Value, true
		}
	}
	return nil, false
}

// ParamString returns the parameter value when it is an SF string.
func ParamString(params []SFParam, key string) (string, bool) {
	v, ok := ParamValue(params, key)
	if !ok {
		return "", false
	}
	s, ok := v.(string)
	return s, ok
}

// ParamInt64 returns the parameter value when it is an SF integer.
func ParamInt64(params []SFParam, key string) (int64, bool) {
	v, ok := ParamValue(params, key)
	if !ok {
		return 0, false
	}
	switch n := v.(type) {
	case int64:
		return n, true
	case int:
		return int64(n), true
	}
	return 0, false
}

// ParamBool returns the parameter value when it is an SF Boolean. A
// parameter written without "=value" parses as Boolean true.
func ParamBool(params []SFParam, key string) (bool, bool) {
	v, ok := ParamValue(params, key)
	if !ok {
		return false, false
	}
	b, ok := v.(bool)
	return b, ok
}

// sfParser is a small RFC 8941 parser covering the constructs used by
// HTTP Message Signatures: dictionaries, inner lists, strings (with
// escapes), tokens, integers, decimals, Booleans, byte sequences and
// parameters.
type sfParser struct {
	s   string
	pos int
}

func (p *sfParser) errorf(format string, args ...any) error {
	return fmt.Errorf("structured fields parse error at offset %d: %s", p.pos, fmt.Sprintf(format, args...))
}

func (p *sfParser) peek() byte {
	if p.pos >= len(p.s) {
		return 0
	}
	return p.s[p.pos]
}

func (p *sfParser) atEnd() bool { return p.pos >= len(p.s) }

// skipOWS consumes optional spaces and horizontal tabs (RFC 8941 OWS).
func (p *sfParser) skipOWS() {
	for p.pos < len(p.s) && (p.s[p.pos] == ' ' || p.s[p.pos] == '\t') {
		p.pos++
	}
}

func isLowerAlpha(c byte) bool { return c >= 'a' && c <= 'z' }
func isAlpha(c byte) bool      { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') }
func isDigit(c byte) bool      { return c >= '0' && c <= '9' }

func isKeyChar(c byte) bool {
	return isLowerAlpha(c) || isDigit(c) || c == '_' || c == '-' || c == '.' || c == '*'
}

func (p *sfParser) parseKey() (string, error) {
	start := p.pos
	if p.atEnd() || (!isLowerAlpha(p.peek()) && p.peek() != '*') {
		return "", p.errorf("expected dictionary/parameter key")
	}
	p.pos++
	for p.pos < len(p.s) && isKeyChar(p.s[p.pos]) {
		p.pos++
	}
	return p.s[start:p.pos], nil
}

// ParseDictionary parses an RFC 8941 Dictionary field value.
func ParseDictionary(field string) (*SFDictionary, error) {
	p := &sfParser{s: field}
	p.skipOWS()
	dict := &SFDictionary{byKey: make(map[string]int)}
	if p.atEnd() {
		return dict, nil
	}
	for {
		key, err := p.parseKey()
		if err != nil {
			return nil, err
		}
		p.skipOWS()
		if p.peek() != '=' {
			return nil, p.errorf("expected '=' after dictionary key %q", key)
		}
		p.pos++
		p.skipOWS()

		member := SFMember{Key: key}
		if p.peek() == '(' {
			inner, err := p.parseInnerList()
			if err != nil {
				return nil, err
			}
			member.Inner = inner
		} else {
			item, err := p.parseItem()
			if err != nil {
				return nil, err
			}
			member.Item = item
		}

		if _, exists := dict.byKey[key]; exists {
			return nil, p.errorf("duplicate dictionary key %q", key)
		}
		dict.byKey[key] = len(dict.Members)
		dict.Members = append(dict.Members, member)

		p.skipOWS()
		if p.atEnd() {
			break
		}
		if p.peek() != ',' {
			return nil, p.errorf("expected ',' between dictionary members")
		}
		p.pos++
		p.skipOWS()
		if p.atEnd() {
			return nil, p.errorf("trailing comma in dictionary")
		}
	}
	return dict, nil
}

func (p *sfParser) parseInnerList() (*SFInnerList, error) {
	p.pos++ // consume '('
	inner := &SFInnerList{}
	p.skipOWS()
	for p.peek() != ')' {
		if p.atEnd() {
			return nil, p.errorf("unterminated inner list")
		}
		item, err := p.parseItem()
		if err != nil {
			return nil, err
		}
		inner.Items = append(inner.Items, *item)
		p.skipOWS()
	}
	p.pos++ // consume ')'
	params, err := p.parseParams()
	if err != nil {
		return nil, err
	}
	inner.Params = params
	return inner, nil
}

func (p *sfParser) parseItem() (*SFItem, error) {
	value, err := p.parseBareItem()
	if err != nil {
		return nil, err
	}
	params, err := p.parseParams()
	if err != nil {
		return nil, err
	}
	return &SFItem{Value: value, Params: params}, nil
}

func (p *sfParser) parseParams() ([]SFParam, error) {
	var params []SFParam
	for {
		p.skipOWS()
		if p.peek() != ';' {
			break
		}
		p.pos++ // consume ';'
		p.skipOWS()
		key, err := p.parseKey()
		if err != nil {
			return nil, err
		}
		param := SFParam{Key: key, Value: true}
		if p.peek() == '=' {
			p.pos++
			p.skipOWS()
			value, err := p.parseBareItem()
			if err != nil {
				return nil, err
			}
			param.Value = value
		}
		params = append(params, param)
	}
	return params, nil
}

func (p *sfParser) parseBareItem() (any, error) {
	c := p.peek()
	switch {
	case c == '"':
		return p.parseString()
	case c == ':':
		return p.parseByteSequence()
	case c == '?':
		return p.parseBoolean()
	case c == '-' || isDigit(c):
		return p.parseNumber()
	case isAlpha(c) || c == '*':
		return p.parseToken()
	default:
		return nil, p.errorf("unexpected character %q", string(c))
	}
}

func (p *sfParser) parseString() (string, error) {
	p.pos++ // opening quote
	var b strings.Builder
	for {
		if p.atEnd() {
			return "", p.errorf("unterminated string")
		}
		c := p.s[p.pos]
		switch c {
		case '"':
			p.pos++
			return b.String(), nil
		case '\\':
			p.pos++
			if p.atEnd() {
				return "", p.errorf("unterminated string escape")
			}
			esc := p.s[p.pos]
			if esc != '"' && esc != '\\' {
				return "", p.errorf("invalid string escape \\%c", esc)
			}
			b.WriteByte(esc)
			p.pos++
		default:
			if c < 0x20 || c == 0x7f || c > 0x7e {
				return "", p.errorf("invalid unescaped byte 0x%02x in string", c)
			}
			b.WriteByte(c)
			p.pos++
		}
	}
}

func (p *sfParser) parseByteSequence() ([]byte, error) {
	p.pos++ // opening ':'
	start := p.pos
	for p.pos < len(p.s) && p.s[p.pos] != ':' {
		c := p.s[p.pos]
		if !(isAlpha(c) || isDigit(c) || c == '+' || c == '/' || c == '=') {
			return nil, p.errorf("invalid byte in byte sequence at %d", p.pos)
		}
		p.pos++
	}
	if p.atEnd() {
		return nil, p.errorf("unterminated byte sequence")
	}
	encoded := p.s[start:p.pos]
	p.pos++ // closing ':'
	decoded, err := base64.StdEncoding.DecodeString(encoded)
	if err != nil {
		decoded, err = base64.RawStdEncoding.DecodeString(encoded)
		if err != nil {
			return nil, p.errorf("invalid base64 byte sequence: %v", err)
		}
	}
	return decoded, nil
}

func (p *sfParser) parseBoolean() (bool, error) {
	p.pos++ // '?'
	if p.atEnd() {
		return false, p.errorf("unterminated boolean")
	}
	switch p.s[p.pos] {
	case '1':
		p.pos++
		return true, nil
	case '0':
		p.pos++
		return false, nil
	default:
		return false, p.errorf("expected 0 or 1 after '?'")
	}
}

func (p *sfParser) parseNumber() (any, error) {
	start := p.pos
	if p.peek() == '-' {
		p.pos++
	}
	intDigits := 0
	for p.pos < len(p.s) && isDigit(p.s[p.pos]) {
		p.pos++
		intDigits++
	}
	if intDigits == 0 {
		return nil, p.errorf("expected digits in number")
	}
	if p.peek() == '.' {
		p.pos++
		fracDigits := 0
		for p.pos < len(p.s) && isDigit(p.s[p.pos]) {
			p.pos++
			fracDigits++
		}
		if fracDigits == 0 || fracDigits > 3 {
			return nil, p.errorf("decimal requires 1..3 fractional digits")
		}
		n, err := strconv.ParseFloat(p.s[start:p.pos], 64)
		if err != nil {
			return nil, p.errorf("invalid decimal: %v", err)
		}
		return n, nil
	}
	if intDigits > 15 {
		return nil, p.errorf("integer has more than 15 digits")
	}
	n, err := strconv.ParseInt(p.s[start:p.pos], 10, 64)
	if err != nil {
		return nil, p.errorf("invalid integer: %v", err)
	}
	return n, nil
}

func (p *sfParser) parseToken() (SFToken, error) {
	start := p.pos
	p.pos++ // first char already validated as alpha or '*'
	for p.pos < len(p.s) {
		c := p.s[p.pos]
		if isAlpha(c) || isDigit(c) || c == '_' || c == '.' || c == '-' || c == '*' || c == ':' || c == '/' {
			p.pos++
			continue
		}
		break
	}
	return SFToken(p.s[start:p.pos]), nil
}

// SerializeSFString returns the canonical RFC 8941 serialization of a string,
// escaping backslashes and double quotes.
func SerializeSFString(s string) string {
	var b strings.Builder
	b.WriteByte('"')
	for _, r := range s {
		switch r {
		case '\\':
			b.WriteString(`\\`)
		case '"':
			b.WriteString(`\"`)
		default:
			b.WriteRune(r)
		}
	}
	b.WriteByte('"')
	return b.String()
}

func serializeBareValue(b *strings.Builder, value any) error {
	switch v := value.(type) {
	case string:
		b.WriteString(SerializeSFString(v))
	case SFToken:
		b.WriteString(string(v))
	case bool:
		if v {
			b.WriteString("?1")
		} else {
			b.WriteString("?0")
		}
	case int64:
		b.WriteString(strconv.FormatInt(v, 10))
	case int:
		b.WriteString(strconv.Itoa(v))
	case float64:
		b.WriteString(strconv.FormatFloat(v, 'f', -1, 64))
	case []byte:
		b.WriteByte(':')
		b.WriteString(base64.StdEncoding.EncodeToString(v))
		b.WriteByte(':')
	default:
		return fmt.Errorf("unsupported structured-field value type %T", value)
	}
	return nil
}

func serializeParam(b *strings.Builder, param SFParam) error {
	b.WriteByte(';')
	b.WriteString(param.Key)
	if truth, ok := param.Value.(bool); ok && truth {
		return nil // canonical bare ";key" for Boolean true
	}
	b.WriteByte('=')
	return serializeBareValue(b, param.Value)
}

// SerializeItem canonicalizes a bare item and its parameters.
func SerializeItem(item SFItem) (string, error) {
	var b strings.Builder
	if err := serializeBareValue(&b, item.Value); err != nil {
		return "", err
	}
	for _, param := range item.Params {
		if err := serializeParam(&b, param); err != nil {
			return "", err
		}
	}
	return b.String(), nil
}

// SerializeInnerList canonicalizes an inner list and its parameters.
func SerializeInnerList(inner SFInnerList) (string, error) {
	var b strings.Builder
	b.WriteByte('(')
	for i, item := range inner.Items {
		if i > 0 {
			b.WriteByte(' ')
		}
		s, err := SerializeItem(item)
		if err != nil {
			return "", err
		}
		b.WriteString(s)
	}
	b.WriteByte(')')
	for _, param := range inner.Params {
		if err := serializeParam(&b, param); err != nil {
			return "", err
		}
	}
	return b.String(), nil
}
