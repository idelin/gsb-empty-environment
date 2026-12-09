package toml

func (p *Parser) stepTopStart(b byte) (bool, error) {
	switch b {
	case ' ', '\t':
		_, err := p.consume(b)
		return true, err
	case '\n':
		_, err := p.consume(b)
		return true, err
	case '\r':
		p.crsaved = p.pos()
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.mode = modeTopCR
		return true, nil
	case '#':
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.commentAfter = modeTopStart
		p.mode = modeComment
		return true, nil
	case '[':
		p.headerPos = p.pos()
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.headerArray = false
		p.mode = modeHeaderOpen
		return true, nil
	default:
		if p.zeroCopy {
			p.keyPath = p.fastKeyPath[:0]
		} else {
			p.keyPath = nil
		}
		p.keyPurpose = keyTop
		p.strBuf = retireBuffer(p.strBuf)
		p.keyBuf = retireBuffer(p.keyBuf)
		p.mode = modeKeyStart
		return false, nil
	}
}

func (p *Parser) stepTopSpace(b byte) (bool, error) {
	switch b {
	case ' ', '\t':
		_, err := p.consume(b)
		return true, err
	case '\n':
		_, err := p.consume(b)
		p.mode = modeTopStart
		return true, err
	case '\r':
		p.crsaved = p.pos()
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.mode = modeTopCR
		return true, nil
	case '#':
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.commentAfter = modeTopStart
		p.mode = modeComment
		return true, nil
	default:
		return false, &ParseError{Position: p.pos(), Message: "expected newline after expression"}
	}
}

func (p *Parser) stepTopCR(b byte) (bool, error) {
	if b != '\n' {
		return false, &ParseError{Position: p.crsaved, Message: "bare carriage return"}
	}
	_, err := p.consume(b)
	if err != nil {
		return false, err
	}
	p.mode = modeTopStart
	return true, nil
}

func (p *Parser) stepComment(b byte) (bool, error) {
	switch b {
	case '\n':
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.mode = p.commentAfter
		return true, nil
	case '\r':
		p.crsaved = p.pos()
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.mode = modeCommentCR
		return true, nil
	case '\t':
		_, err := p.consume(b)
		return true, err
	default:
		if forbiddenSingleControl(b) {
			return false, &ParseError{Position: p.pos(), Message: "control character in comment"}
		}
		_, err := p.consume(b)
		return true, err
	}
}

func (p *Parser) stepCommentCR(b byte) (bool, error) {
	if b != '\n' {
		return false, &ParseError{Position: p.crsaved, Message: "bare carriage return in comment"}
	}
	_, err := p.consume(b)
	if err != nil {
		return false, err
	}
	p.mode = p.commentAfter
	return true, nil
}

func (p *Parser) stepHeaderOpen(b byte) (bool, error) {
	if b != '[' {
		p.headerArray = false
		p.mode = modeHeaderKeyStart
		return false, nil
	}
	_, err := p.consume(b)
	if err != nil {
		return false, err
	}
	p.headerArray = true
	p.mode = modeHeaderKeyStart
	return true, nil
}

func (p *Parser) stepHeaderKeyStart(b byte) (bool, error) {
	switch b {
	case ' ', '\t':
		_, err := p.consume(b)
		return true, err
	case '\n', '\r', '#':
		return false, &ParseError{Position: p.pos(), Message: "newline or comment in table header"}
	case ']':
		return false, &ParseError{Position: p.pos(), Message: "empty table header"}
	default:
		p.keyPath = nil
		p.keyBuf = retireBuffer(p.keyBuf)
		p.keyPurpose = keyHeader
		p.mode = modeKeyStart
		return false, nil
	}
}

func (p *Parser) stepHeaderArrayClose(b byte) (bool, error) {
	if b != ']' {
		return false, &ParseError{Position: p.pos(), Message: "expected closing ]] for array table"}
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	return p.finishHeader(true)
}

func (p *Parser) stepKeyStart(b byte) (bool, error) {
	switch b {
	case ' ', '\t':
		_, err := p.consume(b)
		return true, err
	case '"':
		pos, err := p.consume(b)
		if err != nil {
			return false, err
		}
		if len(p.keyPath) == 0 {
			p.keyStart = pos
		}
		p.strBuf = retireBuffer(p.strBuf)
		p.mode = modeKeyBasic
		return true, nil
	case '\'':
		pos, err := p.consume(b)
		if err != nil {
			return false, err
		}
		if len(p.keyPath) == 0 {
			p.keyStart = pos
		}
		p.strBuf = retireBuffer(p.strBuf)
		p.mode = modeKeyLiteral
		return true, nil
	case '\n', '\r', '#', '=', ']', '}':
		return false, &ParseError{Position: p.pos(), Message: "expected a key"}
	default:
		if !bareKeyByte(b) {
			return false, &ParseError{Position: p.pos(), Message: "invalid bare key character"}
		}
		pos, err := p.consume(b)
		if err != nil {
			return false, err
		}
		if len(p.keyPath) == 0 {
			p.keyStart = pos
		}
		p.keyBuf = append(p.keyBuf[:0], b)
		p.mode = modeBareKey
		return true, nil
	}
}

func (p *Parser) stepBareKey(b byte) (bool, error) {
	if bareKeyByte(b) {
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.keyBuf = append(p.keyBuf, b)
		return true, nil
	}
	if len(p.keyBuf) == 0 {
		return false, &ParseError{Position: p.pos(), Message: "empty bare key"}
	}
	p.keyPath = append(p.keyPath, p.internKey(p.keyBuf))
	p.keyBuf = retireBuffer(p.keyBuf)
	p.mode = modeKeyAfter
	return false, nil
}

func (p *Parser) stepKeyAfter(b byte) (bool, error) {
	switch b {
	case ' ', '\t':
		_, err := p.consume(b)
		return true, err
	case '.':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.mode = modeKeyStart
		return true, nil
	case '=':
		if p.keyPurpose == keyHeader {
			return false, &ParseError{Position: p.pos(), Message: "unexpected = in table header"}
		}
		if err := p.acceptKeyValueEquals(); err != nil {
			return false, err
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.mode = modeValueStart
		return true, nil
	case ']':
		if p.keyPurpose != keyHeader {
			return false, &ParseError{Position: p.pos(), Message: "unexpected ] in key-value"}
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		if p.headerArray {
			p.mode = modeHeaderArrayClose
			return true, nil
		}
		return p.finishHeader(false)
	case '\n', '\r', '#', '}', ',':
		return false, &ParseError{Position: p.pos(), Message: "expected = or closing bracket"}
	default:
		return false, &ParseError{Position: p.pos(), Message: "invalid character after key"}
	}
}

func (p *Parser) acceptKeyValueEquals() error {
	if len(p.keyPath) == 0 {
		return &ParseError{Position: p.keyStart, Message: "empty key"}
	}
	if p.keyPurpose == keyTop {
		if err := p.checkKeyPath(p.keyPath, p.keyStart); err != nil {
			return err
		}
		p.pendingPath = p.keyPath
		p.keyPath = nil
		p.pendingPos = p.keyStart
		return nil
	}
	if len(p.frames) == 0 || p.frames[len(p.frames)-1].kind != frameInline {
		return &ParseError{Position: p.keyStart, Message: "internal inline-table state"}
	}
	f := &p.frames[len(p.frames)-1]
	if err := checkInlinePath(f.table, p.keyPath, p.keyStart); err != nil {
		return err
	}
	f.path = p.keyPath
	f.pos = p.keyStart
	p.keyPath = nil
	return nil
}

func (p *Parser) finishHeader(array bool) (bool, error) {
	if len(p.keyPath) == 0 {
		return false, &ParseError{Position: p.headerPos, Message: "empty table header"}
	}
	current, indexes, err := p.defineHeader(p.keyPath, array, p.headerPos)
	if err != nil {
		return false, err
	}
	p.cur = current
	pathCopy := copyStrings(p.keyPath)
	p.curPath = pathCopy
	p.curIndexes = indexes
	kind := EventTable
	if array {
		kind = EventArrayTable
	}
	ev := Event{
		Kind:          kind,
		Path:          pathCopy,
		ArrayIndexes:  indexes,
		Position:      p.headerPos,
		ValuePosition: p.headerPos,
	}
	if err := p.emit(ev); err != nil {
		return false, err
	}
	p.keyPath = nil
	p.mode = modeTopSpace
	return true, nil
}

func (p *Parser) stepKeyBasic(b byte) (bool, error) {
	switch b {
	case '"':
		pos, err := p.consume(b)
		if err != nil {
			return false, err
		}
		_ = pos
		p.keyPath = append(p.keyPath, p.internKey(p.strBuf))
		p.strBuf = retireBuffer(p.strBuf)
		p.mode = modeKeyAfter
		return true, nil
	case '\\':
		pos, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.escPos = pos
		p.escBase = modeKeyBasic
		p.mode = modeStrBasicEscape
		return true, nil
	case '\n', '\r':
		return false, &ParseError{Position: p.pos(), Message: "newline in quoted key"}
	default:
		if forbiddenStringControl(b, false) {
			return false, &ParseError{Position: p.pos(), Message: "control character in quoted key"}
		}
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.strBuf = append(p.strBuf, b)
		return true, nil
	}
}

func (p *Parser) stepKeyLiteral(b byte) (bool, error) {
	switch b {
	case '\'':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.keyPath = append(p.keyPath, p.internKey(p.strBuf))
		p.strBuf = retireBuffer(p.strBuf)
		p.mode = modeKeyAfter
		return true, nil
	case '\n', '\r':
		return false, &ParseError{Position: p.pos(), Message: "newline in quoted key"}
	default:
		if forbiddenStringControl(b, false) {
			return false, &ParseError{Position: p.pos(), Message: "control character in quoted key"}
		}
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.strBuf = append(p.strBuf, b)
		return true, nil
	}
}

func bareKeyByte(b byte) bool {
	return b >= 'a' && b <= 'z' ||
		b >= 'A' && b <= 'Z' ||
		b >= '0' && b <= '9' ||
		b == '_' || b == '-'
}

func forbiddenSingleControl(b byte) bool {
	return b <= 0x08 || b >= 0x0A && b <= 0x1F || b == 0x7F
}

func forbiddenStringControl(b byte, multiline bool) bool {
	if b == '\t' {
		return false
	}
	if multiline && b == '\n' {
		return false
	}
	return b <= 0x08 || b >= 0x0A && b <= 0x1F || b == 0x7F
}
