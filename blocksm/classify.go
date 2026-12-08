package blocksm

func isSpaceByte(c byte) bool { return c == ' ' || c == '\t' }

func isBlankLine(b []byte) bool {
	for _, c := range b {
		if c != ' ' && c != '\t' {
			return false
		}
	}
	return true
}

// trimTrailingSpaces removes spaces and tabs from the end of the slice.
func trimTrailingSpaces(b []byte) []byte {
	for len(b) > 0 && isSpaceByte(b[len(b)-1]) {
		b = b[:len(b)-1]
	}
	return b
}

// leadingSpaces counts leading spaces, expanding a leading tab to the next
// 4-space tab stop. More than three columns of indentation means the line is
// indented code for our subset (see package documentation).
func leadingSpaces(b []byte) (cols int, rest []byte) {
	i := 0
	for i < len(b) {
		switch b[i] {
		case ' ':
			cols++
			i++
		case '\t':
			cols += 4 - (cols % 4)
			i++
		default:
			return cols, b[i:]
		}
	}
	return cols, b[i:]
}

// atxHeading returns the heading level 1-6 and trimmed content, or ok=false.
// At most three leading spaces are allowed.
func atxHeading(line []byte) (level int, content string, ok bool) {
	cols, rest := leadingSpaces(line)
	if cols > 3 || len(rest) == 0 || rest[0] != '#' {
		return 0, "", false
	}
	n := 0
	for n < len(rest) && rest[n] == '#' {
		n++
	}
	if n > 6 || (n < len(rest) && !isSpaceByte(rest[n])) {
		return 0, "", false
	}
	content = string(trimTrailingSpaces(stripClosingHashes(rest[n:])))
	return n, trimLeftSpaces(content), true
}
func trimLeftSpaces(s string) string {
	i := 0
	for i < len(s) && isSpaceByte(s[i]) {
		i++
	}
	return s[i:]
}

// stripClosingHashes removes a trailing run of # that is preceded by space.
func stripClosingHashes(s []byte) []byte {
	end := len(s)
	for end > 0 && s[end-1] == '#' {
		end--
	}
	if end == len(s) {
		return s
	}
	if end == 0 || isSpaceByte(s[end-1]) {
		return s[:end]
	}
	return s
}

// fenceOpen recognizes an opening fence. indent is the leading column count
// (must be <= 3). It returns the fence byte, run length and trimmed info.
func fenceOpen(line []byte) (fence byte, length int, info string, indent int, ok bool) {
	indent, rest := leadingSpaces(line)
	if indent > 3 || len(rest) == 0 || (rest[0] != '`' && rest[0] != '~') {
		return 0, 0, "", 0, false
	}
	f := rest[0]
	n := 0
	for n < len(rest) && rest[n] == f {
		n++
	}
	if n < 3 {
		return 0, 0, "", 0, false
	}
	tail := trimTrailingSpaces(rest[n:])
	if f == '`' && byteIndex(tail, '`') >= 0 {
		return 0, 0, "", 0, false // info strings cannot contain backticks
	}
	return f, n, trimLeftSpaces(string(tail)), indent, true
}

// fenceClose reports whether rest (the content after container/indent handling)
// closes a fence of the given byte and minimum length. Per CommonMark the
// closing fence may have up to three leading spaces and only trailing spaces.
func fenceClose(rest []byte, indent int, f byte, minLen int) bool {
	if indent > 3 {
		return false
	}
	n := 0
	for n < len(rest) && rest[n] == f {
		n++
	}
	if n < minLen {
		return false
	}
	for _, c := range rest[n:] {
		if c != ' ' && c != '\t' {
			return false
		}
	}
	return true
}

func byteIndex(b []byte, c byte) int {
	for i, x := range b {
		if x == c {
			return i
		}
	}
	return -1
}

// thematicBreak recognizes ---, *** or ___ (3+ repeats, spaces allowed), with
// at most three leading spaces.
func thematicBreak(line []byte) bool {
	cols, rest := leadingSpaces(line)
	if cols > 3 || len(rest) == 0 {
		return false
	}
	c := rest[0]
	if c != '-' && c != '*' && c != '_' {
		return false
	}
	n := 0
	for _, x := range rest {
		switch {
		case x == c:
			n++
		case x == ' ' || x == '\t':
		default:
			return false
		}
	}
	return n >= 3
}

// setextUnderline recognizes === (level 1) or --- (level 2), allowing spaces
// and at most three leading spaces.
func setextUnderline(line []byte) (level int, ok bool) {
	cols, rest := leadingSpaces(line)
	if cols > 3 || len(rest) == 0 {
		return 0, false
	}
	c := rest[0]
	if c != '=' && c != '-' {
		return 0, false
	}
	for _, x := range rest {
		if x != c && x != ' ' && x != '\t' {
			return 0, false
		}
	}
	if c == '=' {
		return 1, true
	}
	return 2, true
}

// tableDelimiter parses a GFM-style delimiter row such as |:---|:--:|---:|.
// On success it returns the per-column alignments.
func tableDelimiter(line string) (align []Alignment, ok bool) {
	s := trimTrailingSpaces([]byte(line))
	s = trimLeftBytes(s)
	if len(s) == 0 {
		return nil, false
	}
	parts := splitTableRow(string(s))
	if len(parts) == 0 {
		return nil, false
	}
	out := make([]Alignment, 0, len(parts))
	for _, cell := range parts {
		a, good := delimiterCell(cell)
		if !good {
			return nil, false
		}
		out = append(out, a)
	}
	return out, true
}

func trimLeftBytes(b []byte) []byte {
	i := 0
	for i < len(b) && isSpaceByte(b[i]) {
		i++
	}
	return b[i:]
}

func delimiterCell(cell string) (Alignment, bool) {
	cell = trimLeftSpaces(trimRightSpaces(cell))
	if len(cell) < 3 || cell[0] != '-' && cell[0] != ':' {
		return AlignNone, false
	}
	left := cell[0] == ':'
	right := cell[len(cell)-1] == ':'
	for i := 0; i < len(cell); i++ {
		c := cell[i]
		if c == '-' || (i == 0 && left) || (i == len(cell)-1 && right) {
			continue
		}
		return AlignNone, false
	}
	dashes := 0
	for _, c := range cell {
		if c == '-' {
			dashes++
		}
	}
	if dashes == 0 {
		return AlignNone, false
	}
	switch {
	case left && right:
		return AlignCenter, true
	case left:
		return AlignLeft, true
	case right:
		return AlignRight, true
	default:
		return AlignNone, true
	}
}

func trimRightSpaces(s string) string {
	end := len(s)
	for end > 0 && isSpaceByte(s[end-1]) {
		end--
	}
	return s[:end]
}
