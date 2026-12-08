package blocksm

// markerKind classifies a structural marker found in a line prefix.
type markerKind int

const (
	mkQuote markerKind = iota
	mkBullet
	mkOrdered
)

// marker is one quote or list marker discovered while scanning a line prefix.
type marker struct {
	kind       markerKind
	col        int // absolute column where the marker begins
	contentCol int // column where this marker's content begins
	ordered    bool
	bullet     byte
	delimiter  byte
	number     int
}

// prefix is the result of stripping the chain of quote/list markers from a line.
type prefix struct {
	markers []marker
	content []byte
	indent  int // leading spaces of content relative to its nearest marker
	blank   bool
}

// parsePrefix scans a full physical line and records the ordered chain of
// block quote and list markers together with the remaining content slice.
// Tabs are expanded to 4-space tab stops while computing columns, so deeply
// indented content (for example a fenced line inside a list item) keeps its
// true indentation even when no marker is recognized at that depth.
func parsePrefix(line []byte) prefix {
	var (
		markers []marker
		col     int
		i       int
	)
	blank := isBlankLine(line)

	for i < len(line) {
		contentStart := i // position after the last recognized marker
		// Consume inter-marker spaces/tabs, tracking columns.
		for i < len(line) && (line[i] == ' ' || line[i] == '\t') {
			if line[i] == '\t' {
				col += 4 - (col % 4)
			} else {
				col++
			}
			i++
		}
		if i >= len(line) {
			break
		}

		if line[i] == '>' {
			startCol := col
			i++
			col++
			if i < len(line) && line[i] == ' ' {
				i++
				col++
			}
			markers = append(markers, marker{
				kind:       mkQuote,
				col:        startCol,
				contentCol: col,
			})
			continue
		}

		if m, adv, ok := tryListMarker(line, i, col); ok {
			markers = append(markers, m)
			i += adv
			col = m.contentCol
			continue
		}

		// Not a marker: the remainder, including the indentation spaces just
		// consumed, is block content. Rewinding preserves indentation so that
		// e.g. a four-space indented fence is not mistaken for a closing fence.
		i = contentStart
		break
	}

	content := line[i:]
	indent := 0
	for indent < len(content) && content[indent] == ' ' {
		indent++
	}
	return prefix{markers: markers, content: content, indent: indent, blank: blank}
}

// tryListMarker attempts to read a bullet or ordered list marker starting at
// line[i] with current column col. It returns the marker, bytes consumed and
// success. A marker requires at least one following space or tab.
func tryListMarker(line []byte, i, col int) (marker, int, bool) {
	start := i
	c := line[i]

	if c == '-' || c == '+' || c == '*' {
		if i+1 >= len(line) || (line[i+1] != ' ' && line[i+1] != '\t') {
			return marker{}, 0, false
		}
		adv, afterCol := consumeMarkerSpacing(line, i+1, col+1)
		return marker{
			kind:       mkBullet,
			col:        col,
			contentCol: afterCol,
			bullet:     c,
		}, (i + 1 + adv) - start, true
	}

	if c >= '0' && c <= '9' {
		j := i
		num := 0
		for j < len(line) && line[j] >= '0' && line[j] <= '9' {
			num = num*10 + int(line[j]-'0')
			j++
			if j-i > 9 { // absurdly long sequence: treat as text
				return marker{}, 0, false
			}
		}
		if j >= len(line) || (line[j] != '.' && line[j] != ')') {
			return marker{}, 0, false
		}
		delim := line[j]
		j++
		if j >= len(line) || (line[j] != ' ' && line[j] != '\t') {
			return marker{}, 0, false
		}
		adv, afterCol := consumeMarkerSpacing(line, j, col+(j-i))
		return marker{
			kind:       mkOrdered,
			col:        col,
			contentCol: afterCol,
			ordered:    true,
			delimiter:  delim,
			number:     num,
		}, (j + adv) - start, true
	}

	return marker{}, 0, false
}

// consumeMarkerSpacing consumes the mandatory one space after a marker plus any
// continuation indentation up to 4 columns, returning bytes consumed and the
// resulting column.
func consumeMarkerSpacing(line []byte, i, col int) (adv, newCol int) {
	consumed := 0
	extra := 0
	for i+consumed < len(line) && extra < 4 {
		c := line[i+consumed]
		if c == ' ' {
			consumed++
			col++
			extra++
		} else if c == '\t' {
			step := 4 - (col % 4)
			consumed++
			col += step
			extra += step
		} else {
			break
		}
	}
	return consumed, col
}
