package toml

import (
	"unicode/utf8"
	"unsafe"
)

func (p *Parser) stepStrOpenDouble(b byte) (bool, error) {
	if b != '"' {
		p.strBase = modeStrBasic
		p.mode = modeStrBasic
		return false, nil
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.mode = modeStrThirdDouble
	return true, nil
}

func (p *Parser) stepStrThirdDouble(b byte) (bool, error) {
	if b != '"' {
		p.strBase = modeStrBasic
		p.quoteN = 0
		if err := p.closeCurrentString(); err != nil {
			return false, err
		}
		return false, nil
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.strBase = modeMLBasic
	p.quoteCh = '"'
	p.quoteN = 0
	p.mode = modeMLStart
	return true, nil
}

func (p *Parser) stepStrOpenSingle(b byte) (bool, error) {
	if b != '\'' {
		p.strBase = modeStrLiteral
		p.mode = modeStrLiteral
		return false, nil
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.mode = modeStrThirdSingle
	return true, nil
}

func (p *Parser) stepStrThirdSingle(b byte) (bool, error) {
	if b != '\'' {
		p.strBase = modeStrLiteral
		p.quoteN = 0
		if err := p.closeCurrentString(); err != nil {
			return false, err
		}
		return false, nil
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.strBase = modeMLLiteral
	p.quoteCh = '\''
	p.quoteN = 0
	p.mode = modeMLStart
	return true, nil
}

func (p *Parser) stepStrBasic(b byte) (bool, error) {
	switch b {
	case '"':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		if err := p.closeCurrentString(); err != nil {
			return false, err
		}
		return true, nil
	case '\\':
		pos, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.escPos = pos
		p.escBase = modeStrBasic
		p.mode = modeStrBasicEscape
		return true, nil
	case '\n', '\r':
		return false, &ParseError{Position: p.pos(), Message: "newline in basic string"}
	default:
		if forbiddenStringControl(b, false) {
			return false, &ParseError{Position: p.pos(), Message: "control character in basic string"}
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.strBuf = append(p.strBuf, b)
		return true, nil
	}
}

func (p *Parser) stepStrLiteral(b byte) (bool, error) {
	switch b {
	case '\'':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		if err := p.closeCurrentString(); err != nil {
			return false, err
		}
		return true, nil
	case '\n', '\r':
		return false, &ParseError{Position: p.pos(), Message: "newline in literal string"}
	default:
		if forbiddenStringControl(b, false) {
			return false, &ParseError{Position: p.pos(), Message: "control character in literal string"}
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.strBuf = append(p.strBuf, b)
		return true, nil
	}
}

func (p *Parser) stepMLStart(b byte) (bool, error) {
	switch b {
	case '\n':
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.mode = p.strBase
		return true, nil
	case '\r':
		p.crsaved = p.pos()
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.mode = modeMLStartCR
		return true, nil
	default:
		p.mode = p.strBase
		return false, nil
	}
}

func (p *Parser) stepMLStartCR(b byte) (bool, error) {
	if b != '\n' {
		return false, &ParseError{Position: p.crsaved, Message: "bare carriage return after string opener"}
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.mode = p.strBase
	return true, nil
}

func (p *Parser) stepMLBasic(b byte) (bool, error) {
	switch b {
	case '"':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.quoteN = 1
		p.mode = modeMLQuote
		return true, nil
	case '\\':
		pos, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.escPos = pos
		p.escBase = modeMLBasic
		p.mode = modeStrBasicEscape
		return true, nil
	case '\n':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.strBuf = append(p.strBuf, '\n')
		return true, nil
	case '\r':
		p.crsaved = p.pos()
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.mode = modeMLCR
		return true, nil
	default:
		if forbiddenStringControl(b, true) {
			return false, &ParseError{Position: p.pos(), Message: "control character in multi-line string"}
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.strBuf = append(p.strBuf, b)
		return true, nil
	}
}

func (p *Parser) stepMLLiteral(b byte) (bool, error) {
	switch b {
	case '\'':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.quoteN = 1
		p.mode = modeMLQuote
		return true, nil
	case '\n':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.strBuf = append(p.strBuf, '\n')
		return true, nil
	case '\r':
		p.crsaved = p.pos()
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.mode = modeMLCR
		return true, nil
	default:
		if forbiddenStringControl(b, true) {
			return false, &ParseError{Position: p.pos(), Message: "control character in multi-line literal string"}
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.strBuf = append(p.strBuf, b)
		return true, nil
	}
}

func (p *Parser) stepMLQuote(b byte) (bool, error) {
	if b == p.quoteCh {
		if p.quoteN >= 5 {
			return false, &ParseError{Position: p.pos(), Message: "too many consecutive string delimiters"}
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.quoteN++
		return true, nil
	}
	if p.quoteN >= 3 {
		extra := p.quoteN - 3
		for i := 0; i < extra; i++ {
			p.strBuf = append(p.strBuf, p.quoteCh)
		}
		if err := p.closeCurrentString(); err != nil {
			return false, err
		}
		return false, nil
	}
	for i := 0; i < p.quoteN; i++ {
		p.strBuf = append(p.strBuf, p.quoteCh)
	}
	p.quoteN = 0
	p.mode = p.strBase
	return false, nil
}

func (p *Parser) closeMultilineQuotes() error {
	extra := p.quoteN - 3
	for i := 0; i < extra; i++ {
		p.strBuf = append(p.strBuf, p.quoteCh)
	}
	return p.closeCurrentString()
}

func (p *Parser) stepMLCR(b byte) (bool, error) {
	if b != '\n' {
		return false, &ParseError{Position: p.crsaved, Message: "bare carriage return in multi-line string"}
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.strBuf = append(p.strBuf, '\n')
	p.mode = p.strBase
	return true, nil
}

func (p *Parser) closeCurrentString() error {
	text := ""
	if p.zeroCopy && len(p.frames) == 0 && len(p.strBuf) != 0 {
		text = unsafe.String(unsafe.SliceData(p.strBuf), len(p.strBuf))
	} else if len(p.strBuf) != 0 {
		text = string(p.strBuf)
	}
	value := Value{Kind: ValueString, Text: text}
	p.strBuf = retireBuffer(p.strBuf)
	p.quoteN = 0
	return p.finishValue(value)
}

func (p *Parser) stepStrBasicEscape(b byte) (bool, error) {
	var out byte
	switch b {
	case 'b':
		out = '\b'
	case 't':
		out = '\t'
	case 'n':
		out = '\n'
	case 'f':
		out = '\f'
	case 'r':
		out = '\r'
	case '"':
		out = '"'
	case '\\':
		out = '\\'
	case 'u', 'U':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.escVal = 0
		if b == 'u' {
			p.escNeed = 4
		} else {
			p.escNeed = 8
		}
		p.mode = modeStrUnicodeEscape
		return true, nil
	default:
		if p.escBase == modeMLBasic {
			switch b {
			case '\n':
				if _, err := p.consume(b); err != nil {
					return false, err
				}
				p.mode = modeEscTrim
				return true, nil
			case '\r':
				p.crsaved = p.pos()
				_, err := p.consume(b)
				if err != nil {
					return false, err
				}
				p.mode = modeEscCR
				return true, nil
			case ' ', '\t':
				if _, err := p.consume(b); err != nil {
					return false, err
				}
				p.mode = modeEscTrimCheck
				return true, nil
			}
		}
		return false, &ParseError{Position: p.escPos, Message: "invalid escape sequence"}
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.strBuf = append(p.strBuf, out)
	p.mode = p.escBase
	return true, nil
}

func (p *Parser) stepStrUnicodeEscape(b byte) (bool, error) {
	v := hexValue(b)
	if v < 0 {
		return false, &ParseError{Position: p.pos(), Message: "expected hexadecimal digit in Unicode escape"}
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.escVal = p.escVal<<4 | uint32(v)
	p.escNeed--
	if p.escNeed != 0 {
		return true, nil
	}
	if p.escVal > utf8.MaxRune || p.escVal >= 0xD800 && p.escVal <= 0xDFFF {
		return false, &ParseError{Position: p.escPos, Message: "Unicode escape is not a scalar value"}
	}
	p.strBuf = utf8.AppendRune(p.strBuf, rune(p.escVal))
	p.mode = p.escBase
	return true, nil
}

func hexValue(b byte) int {
	switch {
	case b >= '0' && b <= '9':
		return int(b - '0')
	case b >= 'a' && b <= 'f':
		return int(b-'a') + 10
	case b >= 'A' && b <= 'F':
		return int(b-'A') + 10
	default:
		return -1
	}
}

func (p *Parser) stepEscTrimCheck(b byte) (bool, error) {
	switch b {
	case ' ', '\t':
		_, err := p.consume(b)
		return true, err
	case '\n':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.mode = modeEscTrim
		return true, nil
	case '\r':
		p.crsaved = p.pos()
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.mode = modeEscCR
		return true, nil
	default:
		return false, &ParseError{Position: p.escPos, Message: "escaped whitespace must end with a newline"}
	}
}

func (p *Parser) stepEscCR(b byte) (bool, error) {
	if b != '\n' {
		return false, &ParseError{Position: p.crsaved, Message: "bare carriage return in string continuation"}
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.mode = modeEscTrim
	return true, nil
}

func (p *Parser) stepEscTrim(b byte) (bool, error) {
	switch b {
	case ' ', '\t', '\n':
		_, err := p.consume(b)
		return true, err
	case '\r':
		p.crsaved = p.pos()
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.mode = modeEscCR
		return true, nil
	default:
		p.mode = p.escBase
		return false, nil
	}
}
