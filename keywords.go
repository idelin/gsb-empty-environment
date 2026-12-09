package sparql

var sparqlKeywords = map[string]StatementKind{
	"SELECT":    StatementSelect,
	"CONSTRUCT": StatementConstruct,
	"ASK":       StatementAsk,
	"DESCRIBE":  StatementDescribe,
	"BASE":      StatementUnknown,
	"PREFIX":    StatementUnknown,
	"WHERE":     StatementUnknown,
	"FROM":      StatementUnknown,
	"NAMED":     StatementUnknown,
	"GRAPH":     StatementUnknown,
	"OPTIONAL":  StatementUnknown,
	"UNION":     StatementUnknown,
	"MINUS":     StatementUnknown,
	"FILTER":    StatementUnknown,
	"BIND":      StatementUnknown,
	"VALUES":    StatementUnknown,
	"GROUP":     StatementUnknown,
	"ORDER":     StatementUnknown,
	"BY":        StatementUnknown,
	"ASC":       StatementUnknown,
	"DESC":      StatementUnknown,
	"HAVING":    StatementUnknown,
	"LIMIT":     StatementUnknown,
	"OFFSET":    StatementUnknown,
	"DISTINCT":  StatementUnknown,
	"REDUCED":   StatementUnknown,
	"AS":        StatementUnknown,
	"SERVICE":   StatementUnknown,
	"SILENT":    StatementUnknown,
	"INSERT":    StatementInsert,
	"DELETE":    StatementDelete,
	"DATA":      StatementData,
	"WITH":      StatementWith,
	"LOAD":      StatementLoad,
	"INTO":      StatementUnknown,
	"CLEAR":     StatementClear,
	"DROP":      StatementDrop,
	"ADD":       StatementAdd,
	"MOVE":      StatementMove,
	"COPY":      StatementCopy,
	"TO":        StatementUnknown,
	"CREATE":    StatementCreate,
	"ALL":       StatementUnknown,
	"DEFAULT":   StatementUnknown,
}

// queryLeadingKeywords are keywords that can start a query or nested query.
var queryLeadingKeywords = map[string]StatementKind{
	"SELECT":    StatementSelect,
	"CONSTRUCT": StatementConstruct,
	"ASK":       StatementAsk,
	"DESCRIBE":  StatementDescribe,
}

var updateLeadingKeywords = map[string]StatementKind{
	"INSERT": StatementInsert,
	"DELETE": StatementDelete,
	"WITH":   StatementWith,
	"LOAD":   StatementLoad,
	"CLEAR":  StatementClear,
	"DROP":   StatementDrop,
	"ADD":    StatementAdd,
	"MOVE":   StatementMove,
	"COPY":   StatementCopy,
	"CREATE": StatementCreate,
}

func canonicalKeyword(text string) (string, bool) {
	if _, ok := sparqlKeywords[text]; ok {
		return text, true
	}
	upper := toUpperASCII(text)
	if _, ok := sparqlKeywords[upper]; ok {
		return upper, true
	}
	return "", false
}

func isKeywordCandidateText(text string) bool {
	if len(text) < 2 || len(text) > 10 {
		return false
	}
	for i := 0; i < len(text); i++ {
		if !isASCIILetter(rune(text[i])) {
			return false
		}
	}
	return true
}

func toUpperASCII(s string) string {
	var b []byte
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c >= 'a' && c <= 'z' {
			if b == nil {
				b = make([]byte, len(s))
				copy(b, s)
			}
			b[i] = c - ('a' - 'A')
		}
	}
	if b == nil {
		return s
	}
	return string(b)
}
