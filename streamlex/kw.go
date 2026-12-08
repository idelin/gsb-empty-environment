package streamlex

// equalBytes reports whether the fixed-buffer keyword equals s. It avoids
// string conversion (and therefore allocation) on the hot path.
func equalBytes(buf []byte, n int, s string) bool {
	if n != len(s) {
		return false
	}
	for i := 0; i < n; i++ {
		if buf[i] != s[i] {
			return false
		}
	}
	return true
}

// classifyKeyword maps a directive head to its directive kind. The empty
// second keyword means no "else if" form was present.
func classifyKeyword(kw1 []byte, n1 int, kw2 []byte, n2 int) (Directive, string) {
	switch {
	case equalBytes(kw1, n1, "if") && n2 == 0:
		return DirIf, ""
	case equalBytes(kw1, n1, "for") && n2 == 0:
		return DirFor, ""
	case equalBytes(kw1, n1, "else"):
		if n2 == 0 {
			return DirElse, ""
		}
		if equalBytes(kw2, n2, "if") {
			return DirElseIf, ""
		}
		return 0, "unknown directive else"
	case equalBytes(kw1, n1, "endif") && n2 == 0:
		return DirEndIf, ""
	case equalBytes(kw1, n1, "endfor") && n2 == 0:
		return DirEndFor, ""
	default:
		return 0, "unknown template directive"
	}
}
