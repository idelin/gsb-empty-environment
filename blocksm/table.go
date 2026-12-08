package blocksm

// parseTableRow splits a pipe-table row into trimmed cells. A backslash
// escapes the following byte so "\|" is a literal pipe and "\\|" is a
// backslash followed by a cell separator. A leading or trailing pipe is a
// border and does not create empty cells.
func parseTableRow(line string) []string {
	var cells []string
	var cur []byte
	flush := func() {
		cells = append(cells, string(trimCell(cur)))
		cur = cur[:0]
	}
	for i := 0; i < len(line); i++ {
		c := line[i]
		switch c {
		case '\\':
			if i+1 < len(line) {
				cur = append(cur, line[i+1])
				i++
			} else {
				cur = append(cur, '\\')
			}
		case '|':
			flush()
		default:
			cur = append(cur, c)
		}
	}
	flush()

	if len(cells) >= 2 {
		if cells[0] == "" {
			cells = cells[1:]
		}
		if len(cells) >= 1 && cells[len(cells)-1] == "" {
			cells = cells[:len(cells)-1]
		}
	}
	return cells
}

func trimCell(b []byte) []byte {
	start := 0
	for start < len(b) && isSpaceByte(b[start]) {
		start++
	}
	end := len(b)
	for end > start && isSpaceByte(b[end-1]) {
		end--
	}
	return b[start:end]
}

// splitTableRow is the byte-free alias used during delimiter validation.
func splitTableRow(line string) []string { return parseTableRow(line) }
