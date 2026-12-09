package toml

func (p *Parser) stepValueStart(b byte) (bool, error) {
	if b == ' ' || b == '\t' {
		_, err := p.consume(b)
		return true, err
	}
	switch b {
	case '\n', '\r', '#', ',', ']', '}':
		return false, &ParseError{Position: p.pos(), Message: "expected a value"}
	}
	p.valuePos = p.pos()
	p.token = retireBuffer(p.token)
	switch b {
	case '"':
		pos, err := p.consume(b)
		if err != nil {
			return false, err
		}
		_ = pos
		p.strBuf = retireBuffer(p.strBuf)
		p.mode = modeStrOpenDouble
		return true, nil
	case '\'':
		pos, err := p.consume(b)
		if err != nil {
			return false, err
		}
		_ = pos
		p.strBuf = retireBuffer(p.strBuf)
		p.mode = modeStrOpenSingle
		return true, nil
	case '[':
		if len(p.frames) >= 4096 {
			return false, &ParseError{Position: p.valuePos, Message: "value nesting is too deep"}
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.frames = append(p.frames, frame{kind: frameArray, valuePos: p.valuePos})
		p.mode = modeArrayStart
		return true, nil
	case '{':
		if len(p.frames) >= 4096 {
			return false, &ParseError{Position: p.valuePos, Message: "value nesting is too deep"}
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.frames = append(p.frames, frame{kind: frameInline, table: newValueTable(), valuePos: p.valuePos})
		p.mode = modeInlineStart
		return true, nil
	default:
		if forbiddenSingleControl(b) {
			return false, &ParseError{Position: p.pos(), Message: "control character in value"}
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.token = append(p.token, b)
		p.mode = modeToken
		return true, nil
	}
}

func (p *Parser) stepToken(b byte) (bool, error) {
	switch b {
	case ' ', '\t', '\n', '\r', '#', ',', ']', '}':
		if b == ' ' && len(p.token) == 10 && dateOnlyCandidate(p.token) {
			if _, err := p.consume(b); err != nil {
				return false, err
			}
			p.mode = modeTokenDateSpace
			return true, nil
		}
		if err := p.finishToken(); err != nil {
			return false, err
		}
		return false, nil
	default:
		if forbiddenSingleControl(b) {
			return false, &ParseError{Position: p.pos(), Message: "control character in value"}
		}
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.token = append(p.token, b)
		return true, nil
	}
}

func (p *Parser) stepTokenDateSpace(b byte) (bool, error) {
	if b >= '0' && b <= '9' {
		p.token = append(p.token, ' ')
		p.mode = modeToken
		return false, nil
	}
	if err := p.finishToken(); err != nil {
		return false, err
	}
	return false, nil
}

func (p *Parser) finishToken() error {
	if len(p.token) == 0 {
		return &ParseError{Position: p.valuePos, Message: "empty value"}
	}
	token := p.token
	p.token = retireBuffer(p.token)
	value, terr := parseScalarToken(token, p.valuePos)
	if terr != nil {
		return terr
	}
	return p.finishValue(value)
}

func dateOnlyCandidate(token []byte) bool {
	if len(token) != 10 || token[4] != '-' || token[7] != '-' {
		return false
	}
	for i, b := range token {
		if i == 4 || i == 7 {
			continue
		}
		if b < '0' || b > '9' {
			return false
		}
	}
	return true
}

func (p *Parser) finishValue(value Value) error {
	if len(p.frames) != 0 {
		top := &p.frames[len(p.frames)-1]
		switch top.kind {
		case frameArray:
			top.array = append(top.array, value)
			p.mode = modeArrayAfterValue
			return nil
		case frameInline:
			insertInlineValue(top.table, top.path, value, top.pos)
			top.path = nil
			p.mode = modeInlineAfterValue
			return nil
		}
	}
	path := p.pendingPath
	p.insertKeyValue(path, value.Kind, p.pendingPos)
	var indexes []int
	if len(p.curIndexes) != 0 {
		indexes = make([]int, 0, len(p.curIndexes)+len(path))
		indexes = append(indexes, p.curIndexes...)
		for range path {
			indexes = append(indexes, -1)
		}
	}
	var full []string
	if len(p.curPath) == 0 {
		full = path
	} else if p.zeroCopy {
		full = p.fastFull[:0]
		full = append(full, p.curPath...)
		full = append(full, path...)
	} else {
		full = make([]string, 0, len(p.curPath)+len(path))
		full = append(full, p.curPath...)
		full = append(full, path...)
	}
	ev := Event{
		Kind:          EventKeyValue,
		Path:          full,
		ArrayIndexes:  indexes,
		Position:      p.pendingPos,
		ValuePosition: p.valuePos,
		Value:         value,
	}
	if err := p.emit(ev); err != nil {
		return err
	}
	if p.zeroCopy {
		p.fastKeyPath = path[:0]
		if len(p.curPath) != 0 {
			p.fastFull = full[:0]
		}
	}
	p.keyPath = nil
	p.pendingPath = nil
	p.mode = modeTopSpace
	return nil
}

func (p *Parser) stepArrayStart(b byte) (bool, error) {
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
		p.mode = modeArrayStartCR
		return true, nil
	case '#':
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.commentAfter = modeArrayStart
		p.mode = modeComment
		return true, nil
	case ']':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		return p.closeArray()
	default:
		p.mode = modeValueStart
		return false, nil
	}
}

func (p *Parser) stepArrayStartCR(b byte) (bool, error) {
	if b != '\n' {
		return false, &ParseError{Position: p.crsaved, Message: "bare carriage return in array"}
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.mode = modeArrayStart
	return true, nil
}

func (p *Parser) stepArrayAfterValue(b byte) (bool, error) {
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
		p.mode = modeArrayAfterCR
		return true, nil
	case '#':
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.commentAfter = modeArrayAfterValue
		p.mode = modeComment
		return true, nil
	case ',':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.mode = modeArrayAfterComma
		return true, nil
	case ']':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		return p.closeArray()
	default:
		return false, &ParseError{Position: p.pos(), Message: "expected comma or ] in array"}
	}
}

func (p *Parser) stepArrayAfterCR(b byte) (bool, error) {
	if b != '\n' {
		return false, &ParseError{Position: p.crsaved, Message: "bare carriage return in array"}
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.mode = modeArrayAfterValue
	return true, nil
}

func (p *Parser) stepArrayAfterComma(b byte) (bool, error) {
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
		p.mode = modeArrayCommaCR
		return true, nil
	case '#':
		_, err := p.consume(b)
		if err != nil {
			return false, err
		}
		p.commentAfter = modeArrayAfterComma
		p.mode = modeComment
		return true, nil
	case ']':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		return p.closeArray()
	default:
		p.mode = modeValueStart
		return false, nil
	}
}

func (p *Parser) stepArrayCommaCR(b byte) (bool, error) {
	if b != '\n' {
		return false, &ParseError{Position: p.crsaved, Message: "bare carriage return in array"}
	}
	if _, err := p.consume(b); err != nil {
		return false, err
	}
	p.mode = modeArrayAfterComma
	return true, nil
}

func (p *Parser) closeArray() (bool, error) {
	if len(p.frames) == 0 || p.frames[len(p.frames)-1].kind != frameArray {
		return false, &ParseError{Position: p.pos(), Message: "internal array state"}
	}
	f := p.frames[len(p.frames)-1]
	p.frames = p.frames[:len(p.frames)-1]
	p.valuePos = f.valuePos
	value := Value{Kind: ValueArray, Array: f.array}
	if err := p.finishValue(value); err != nil {
		return false, err
	}
	return true, nil
}

func (p *Parser) stepInlineStart(b byte) (bool, error) {
	switch b {
	case ' ', '\t':
		_, err := p.consume(b)
		return true, err
	case '}':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		return p.closeInline()
	case '\n', '\r', '#':
		return false, &ParseError{Position: p.pos(), Message: "newline or comment in inline table"}
	default:
		p.keyPath = nil
		p.keyBuf = retireBuffer(p.keyBuf)
		p.keyPurpose = keyInline
		p.mode = modeKeyStart
		return false, nil
	}
}

func (p *Parser) stepInlineAfterValue(b byte) (bool, error) {
	switch b {
	case ' ', '\t':
		_, err := p.consume(b)
		return true, err
	case '}':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		return p.closeInline()
	case ',':
		if _, err := p.consume(b); err != nil {
			return false, err
		}
		p.mode = modeInlineAfterComma
		return true, nil
	case '\n', '\r', '#':
		return false, &ParseError{Position: p.pos(), Message: "newline or comment in inline table"}
	default:
		return false, &ParseError{Position: p.pos(), Message: "expected comma or } in inline table"}
	}
}

func (p *Parser) stepInlineAfterComma(b byte) (bool, error) {
	switch b {
	case ' ', '\t':
		_, err := p.consume(b)
		return true, err
	case '}':
		return false, &ParseError{Position: p.pos(), Message: "trailing comma in inline table"}
	case '\n', '\r', '#':
		return false, &ParseError{Position: p.pos(), Message: "newline or comment in inline table"}
	default:
		p.keyPath = nil
		p.keyBuf = retireBuffer(p.keyBuf)
		p.keyPurpose = keyInline
		p.mode = modeKeyStart
		return false, nil
	}
}

func (p *Parser) closeInline() (bool, error) {
	if len(p.frames) == 0 || p.frames[len(p.frames)-1].kind != frameInline {
		return false, &ParseError{Position: p.pos(), Message: "internal inline-table state"}
	}
	f := p.frames[len(p.frames)-1]
	p.frames = p.frames[:len(p.frames)-1]
	p.valuePos = f.valuePos
	value := valueTableFromNode(f.table)
	if err := p.finishValue(value); err != nil {
		return false, err
	}
	return true, nil
}
