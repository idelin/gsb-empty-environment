package kdl

import "bytes"

const fastWordDelimiters = " \t\n\r\v\f/#\"\\(){}[];=,"

// feedNormalFast handles long runs of ASCII horizontal whitespace and bare
// word bytes without entering the per-byte lexWord state. It returns the next
// unprocessed index. A word reaching the end of a chunk is buffered through
// the ordinary lexWord state so arbitrary byte splits remain equivalent.
func (p *Parser) feedNormalFast(data []byte, index int) (int, error) {
	for index < len(data) {
		b := data[index]

		if p.crPending && b != '\n' {
			p.pos.Line++
			p.pos.Column = 1
			p.pos.RuneColumn = 1
			p.crPending = false
		}
		start := p.pos

		if b == ' ' || b == '\t' {
			end := index + 1
			for end < len(data) && (data[end] == ' ' || data[end] == '\t') {
				end++
			}
			n := end - index
			p.pos.Offset += n
			p.pos.Column += n
			p.pos.RuneColumn += n
			index = end
			continue
		}

		if isASCIINewlineByte(b) {
			p.crlfLF = p.crPending && b == '\n'
			p.advancePosition(b)
			if err := p.newline(b, start); err != nil {
				return index, err
			}
			index++
			continue
		}

		if b >= 0x80 {
			return index, nil
		}

		if !wordContinuationByte(b) {
			return index, nil
		}

		relative := bytes.IndexAny(data[index:], fastWordDelimiters)
		end := len(data)
		if relative >= 0 {
			end = index + relative
		}

		if end == len(data) {
			if err := p.flushPendingEntry(); err != nil {
				return index, err
			}
			p.noteSlashEntryTarget()
			p.word = append(p.word[:0], data[index:end]...)
			p.wordStart = start
			p.lex = lexWord
			p.pos.Offset += end - index
			p.pos.Column += end - index
			p.pos.RuneColumn += countUTF8Runes(data[index:end])
			return end, nil
		}

		word := string(data[index:end])
		runeCount := countUTF8Runes(data[index:end])
		p.pos.Offset += end - index
		p.pos.Column += end - index
		p.pos.RuneColumn += runeCount
		endPosition := p.pos

		if err := p.flushPendingEntry(); err != nil {
			return index, err
		}
		p.noteSlashEntryTarget()
		if err := p.onWord(word, start, endPosition); err != nil {
			return index, err
		}
		index = end
	}
	return index, nil
}

func countUTF8Runes(data []byte) int {
	count := 0
	for _, b := range data {
		if b < 0x80 || b >= 0xC0 {
			count++
		}
	}
	return count
}
