package sqlguard

import (
	"fmt"
	"strconv"
	"strings"
	"unicode"
	"unicode/utf8"
)

// Lexer is a strict, dialect-aware SQL lexer. A Lexer value is single-use.
type Lexer struct {
	config Config
	input  string
	base   int
	offset int
	tokens []Token
}

// NewLexer creates a lexer for query. The dialect must be concrete.
func NewLexer(query string, dialect Dialect, opts ...Option) (*Lexer, error) {
	config, err := resolveConfig(dialect, opts)
	if err != nil {
		return nil, err
	}
	return &Lexer{config: config, input: query}, nil
}

// NewLexerWithConfig creates a lexer from a Config.
func NewLexerWithConfig(query string, config Config) (*Lexer, error) {
	resolved, err := resolveConfigValue(config, nil)
	if err != nil {
		return nil, err
	}
	return &Lexer{config: resolved, input: query}, nil
}

// Scan lexes the input. Comments are returned as TokenComment tokens;
// Normalize and Parse omit them from structural comparisons.
func (l *Lexer) Scan() ([]Token, error) {
	tokens, err := scan(l.input, l.config, 0)
	if err != nil {
		return nil, err
	}
	l.tokens = tokens
	return tokens, nil
}

// Lex tokenizes a query, including comments.
func Lex(query string, dialect Dialect, opts ...Option) ([]Token, error) {
	lexer, err := NewLexer(query, dialect, opts...)
	if err != nil {
		return nil, err
	}
	return lexer.Scan()
}

// Tokenize is an alias for Lex.
func Tokenize(query string, dialect Dialect, opts ...Option) ([]Token, error) {
	return Lex(query, dialect, opts...)
}

// LexWithConfig tokenizes a query using cfg.
func LexWithConfig(query string, cfg Config) ([]Token, error) {
	lexer, err := NewLexerWithConfig(query, cfg)
	if err != nil {
		return nil, err
	}
	return lexer.Scan()
}

// Normalize returns significant tokens in canonical SQL order. Comments and
// whitespace are omitted.
func Normalize(query string, dialect Dialect, opts ...Option) ([]Token, error) {
	config, err := resolveConfig(dialect, opts)
	if err != nil {
		return nil, err
	}
	return normalize(query, config)
}

func normalize(query string, config Config) ([]Token, error) {
	tokens, err := scan(query, config, 0)
	if err != nil {
		return nil, err
	}
	significant := make([]Token, 0, len(tokens))
	for _, token := range tokens {
		if token.Kind != TokenComment {
			significant = append(significant, token)
		}
	}
	return significant, nil
}

func scan(input string, config Config, base int) ([]Token, error) {
	if offset, ok := firstInvalidUTF8(input); ok {
		return nil, &LexError{Offset: base + offset, Message: "invalid UTF-8"}
	}
	if offset := strings.IndexByte(input, 0); offset >= 0 {
		return nil, &LexError{Offset: base + offset, Message: "NUL byte is not valid SQL text"}
	}
	lexer := &Lexer{config: config, input: input, base: base}
	if err := lexer.scanAll(base); err != nil {
		return nil, err
	}
	return lexer.tokens, nil
}

func firstInvalidUTF8(input string) (int, bool) {
	for offset := 0; offset < len(input); {
		r, size := utf8.DecodeRuneInString(input[offset:])
		if r == utf8.RuneError && size == 1 {
			return offset, true
		}
		offset += size
	}
	return 0, false
}

func (l *Lexer) scanAll(base int) error {
	for l.offset < len(l.input) {
		c := l.input[l.offset]
		if isSQLSpace(c) {
			l.offset++
			continue
		}
		if c == 0 {
			return l.errorf(l.offset, "NUL byte is not valid SQL text")
		}
		if c < 0x20 || c == 0x7f {
			return l.errorf(l.offset, "unexpected control byte 0x%02x", c)
		}

		switch {
		case c == '-' && l.peek(1) == '-' && l.lineCommentStarts():
			l.scanLineComment(base)
		case c == '#' && l.config.Dialect == DialectMySQL:
			l.scanLineComment(base)
		case c == '/' && l.peek(1) == '*':
			if l.config.Dialect == DialectMySQL && l.peek(2) == '!' {
				if err := l.scanMySQLConditionalComment(base); err != nil {
					return err
				}
			} else {
				if err := l.scanBlockComment(base); err != nil {
					return err
				}
			}
		case l.startsPrefixedString():
			if err := l.scanPrefixedString(base); err != nil {
				return err
			}
		case c == '\'':
			if err := l.scanQuotedString(base, "", '\'', l.config.Dialect == DialectMySQL && !l.config.NoBackslashEscapes, l.offset); err != nil {
				return err
			}
		case c == '"':
			switch l.config.Dialect {
			case DialectPostgreSQL, DialectSQLite:
				if err := l.scanQuotedIdentifier(base, '"'); err != nil {
					return err
				}
			case DialectMySQL:
				if err := l.scanQuotedString(base, "", '"', !l.config.NoBackslashEscapes, l.offset); err != nil {
					return err
				}
			}
		case c == '`' && (l.config.Dialect == DialectMySQL || l.config.Dialect == DialectSQLite):
			if err := l.scanQuotedIdentifier(base, '`'); err != nil {
				return err
			}
		case c == '[' && l.config.Dialect == DialectSQLite:
			if err := l.scanBracketIdentifier(base); err != nil {
				return err
			}
		case c == ';':
			l.emit(base, TokenSemicolon, l.offset, l.offset+1, ";", "")
			l.offset++
		case c == '(' || c == ')' || c == ',' || c == '.' || c == '{' || c == '}' ||
			(c == '[' && l.config.Dialect != DialectSQLite) || c == ']':
			l.emit(base, TokenPunctuation, l.offset, l.offset+1, string(c), string(c))
			l.offset++
		case c == '$' && l.config.Dialect == DialectPostgreSQL:
			if err := l.scanDollarConstruct(base); err != nil {
				return err
			}
		case c == '$' && l.config.Dialect == DialectSQLite && isParameterStart(l.peekRune(1)):
			if err := l.scanSQLiteParameter(base, '$'); err != nil {
				return err
			}
		case c == '?' && (l.config.Dialect == DialectMySQL || l.config.Dialect == DialectSQLite):
			l.scanQuestionPlaceholder(base)
		case c == ':' && l.config.Dialect == DialectSQLite && isParameterStart(l.peekRune(1)):
			if err := l.scanSQLiteParameter(base, ':'); err != nil {
				return err
			}
		case c == '@' && l.config.Dialect == DialectSQLite && isParameterStart(l.peekRune(1)):
			if err := l.scanSQLiteParameter(base, '@'); err != nil {
				return err
			}
		case c == '$' && l.config.Dialect == DialectMySQL:
			if isIdentifierStartByte(l.peek(1)) || isDigit(l.peek(1)) {
				if err := l.scanWord(base); err != nil {
					return err
				}
			} else {
				l.scanOperator(base)
			}
		case isIdentifierStartByte(c):
			if err := l.scanWord(base); err != nil {
				return err
			}
		case isDigit(c) && l.config.Dialect == DialectMySQL && l.startsMySQLDigitIdentifier():
			if err := l.scanWord(base); err != nil {
				return err
			}
		case isDigit(c) || (c == '.' && isDigit(l.peek(1))):
			l.scanNumber(base)
		case isOperatorByte(c):
			l.scanOperator(base)
		default:
			r, size := utf8.DecodeRuneInString(l.input[l.offset:])
			if r == utf8.RuneError && size == 1 {
				return l.errorf(l.offset, "invalid UTF-8")
			}
			return l.errorf(l.offset, "unexpected character %q", r)
		}
	}
	return nil
}

func (l *Lexer) emit(base int, kind TokenKind, start, end int, text, value string) {
	l.tokens = append(l.tokens, Token{
		Kind:  kind,
		Text:  text,
		Value: value,
		Start: base + start,
		End:   base + end,
	})
}

func (l *Lexer) emitToken(base int, token Token, start, end int) {
	token.Start = base + start
	token.End = base + end
	l.tokens = append(l.tokens, token)
}

func (l *Lexer) errorf(offset int, format string, args ...any) error {
	return &LexError{Offset: l.base + offset, Message: fmt.Sprintf(format, args...)}
}

func (l *Lexer) peek(distance int) byte {
	position := l.offset + distance
	if position < 0 || position >= len(l.input) {
		return 0
	}
	return l.input[position]
}

func (l *Lexer) peekRune(distance int) rune {
	position := l.offset + distance
	if position < 0 || position >= len(l.input) {
		return 0
	}
	r, _ := utf8.DecodeRuneInString(l.input[position:])
	return r
}

func (l *Lexer) lineCommentStarts() bool {
	if l.config.Dialect != DialectMySQL {
		return true
	}
	next := l.peek(2)
	return next == 0 || next <= 0x20 || next == 0x7f
}

func (l *Lexer) scanLineComment(base int) {
	start := l.offset
	l.offset += 1
	for l.offset < len(l.input) && l.input[l.offset] != '\n' && l.input[l.offset] != '\r' {
		l.offset++
	}
	text := l.input[start:l.offset]
	l.emit(base, TokenComment, start, l.offset, text, "line")
}

func (l *Lexer) scanBlockComment(base int) error {
	start := l.offset
	depth := 1
	l.offset += 2
	for l.offset < len(l.input) {
		switch {
		case l.config.Dialect == DialectPostgreSQL && l.peek(0) == '/' && l.peek(1) == '*':
			depth++
			l.offset += 2
		case l.peek(0) == '*' && l.peek(1) == '/':
			depth--
			l.offset += 2
			if depth == 0 {
				l.emit(base, TokenComment, start, l.offset, l.input[start:l.offset], "block")
				return nil
			}
		default:
			_, size := utf8.DecodeRuneInString(l.input[l.offset:])
			if size == 0 {
				size = 1
			}
			l.offset += size
		}
	}
	return l.errorf(start, "unterminated block comment")
}

func (l *Lexer) scanMySQLConditionalComment(base int) error {
	start := l.offset
	close := strings.Index(l.input[start+3:], "*/")
	if close < 0 {
		return l.errorf(start, "unterminated MySQL conditional comment")
	}
	close += start + 3
	end := close + 2
	contentStart := start + 3

	version, digits := parseCommentVersion(l.input[contentStart:close])
	if digits > 0 && l.config.MySQLVersion < version {
		l.emit(base, TokenComment, start, end, l.input[start:end], "conditional")
		l.offset = end
		return nil
	}
	if digits > 0 {
		contentStart += digits
	}

	inner := l.input[contentStart:close]
	tokens, err := scan(inner, l.config, base+contentStart)
	if err != nil {
		return err
	}
	for index := range tokens {
		if tokens[index].Kind != TokenComment {
			tokens[index].FromConditionalComment = true
		}
	}
	l.tokens = append(l.tokens, tokens...)
	l.offset = end
	return nil
}

func parseCommentVersion(content string) (uint32, int) {
	index := 0
	for index < len(content) && isDigit(content[index]) {
		index++
	}
	if index < 5 {
		return 0, 0
	}
	value, err := strconv.ParseUint(content[:index], 10, 32)
	if err != nil {
		return ^uint32(0), index
	}
	return uint32(value), index
}

func (l *Lexer) startsPrefixedString() bool {
	c := l.input[l.offset]
	if l.offset+1 >= len(l.input) {
		return false
	}
	next := l.peek(1)
	switch l.config.Dialect {
	case DialectPostgreSQL:
		if (c == 'E' || c == 'e' || c == 'B' || c == 'b' || c == 'X' || c == 'x' || c == 'N' || c == 'n') && next == '\'' {
			return true
		}
		return (c == 'U' || c == 'u') && next == '&' && l.peek(2) == '\''
	case DialectMySQL:
		if (c == 'N' || c == 'n' || c == 'B' || c == 'b' || c == 'X' || c == 'x') && next == '\'' {
			return true
		}
		if c == '_' {
			index := l.offset + 1
			for index < len(l.input) && (isASCIILetter(l.input[index]) || isDigit(l.input[index]) || l.input[index] == '_') {
				index++
			}
			return index > l.offset+1 && index < len(l.input) && l.input[index] == '\''
		}
	case DialectSQLite:
		return (c == 'X' || c == 'x' || c == 'N' || c == 'n') && next == '\''
	}
	return false
}

func (l *Lexer) scanPrefixedString(base int) error {
	start := l.offset
	prefixEnd := start
	for prefixEnd < len(l.input) && l.input[prefixEnd] != '\'' {
		prefixEnd++
	}
	prefix := l.input[start:prefixEnd]
	l.offset = prefixEnd

	escapeBackslash := false
	switch l.config.Dialect {
	case DialectPostgreSQL:
		escapeBackslash = strings.EqualFold(prefix, "E")
	case DialectMySQL:
		escapeBackslash = !l.config.NoBackslashEscapes && !strings.HasPrefix(prefix, "X") && !strings.HasPrefix(prefix, "x")
	}
	return l.scanQuotedString(base, prefix, '\'', escapeBackslash, start)
}

func (l *Lexer) scanQuotedString(base int, prefix string, quote byte, escapeBackslash bool, tokenStart int) error {
	if l.offset >= len(l.input) || l.input[l.offset] != quote {
		return l.errorf(l.offset, "internal string scanner state error")
	}
	l.offset++
	var value strings.Builder
	for l.offset < len(l.input) {
		c := l.input[l.offset]
		if c == quote {
			if l.peek(1) == quote {
				value.WriteByte(quote)
				l.offset += 2
				continue
			}
			l.offset++
			token := Token{
				Kind:   TokenString,
				Text:   l.input[tokenStart:l.offset],
				Value:  value.String(),
				Prefix: prefix,
			}
			l.emitToken(base, token, tokenStart, l.offset)
			return nil
		}
		if c == '\\' && escapeBackslash {
			l.offset++
			if l.offset >= len(l.input) {
				return l.errorf(tokenStart, "unterminated escape string")
			}
			decoded, consumed := decodeBackslash(l.input[l.offset:])
			value.WriteString(decoded)
			l.offset += consumed
			continue
		}
		r, size := utf8.DecodeRuneInString(l.input[l.offset:])
		if r == utf8.RuneError && size == 1 {
			return l.errorf(l.offset, "invalid UTF-8 in string literal")
		}
		value.WriteString(l.input[l.offset : l.offset+size])
		l.offset += size
	}
	return l.errorf(tokenStart, "unterminated string literal")
}

func decodeBackslash(input string) (string, int) {
	if input == "" {
		return "", 0
	}
	switch input[0] {
	case '0':
		return "\x00", 1
	case 'b':
		return "\b", 1
	case 'f':
		return "\f", 1
	case 'n':
		return "\n", 1
	case 'r':
		return "\r", 1
	case 't':
		return "\t", 1
	case 'Z':
		return "\x1a", 1
	case '\\', '\'', '"':
		return input[:1], 1
	case 'x':
		index := 1
		for index < len(input) && index <= 2 && isHex(input[index]) {
			index++
		}
		if index == 1 {
			return "x", 1
		}
		value, _ := strconv.ParseUint(input[1:index], 16, 8)
		return string(byte(value)), index
	case 'u', 'U':
		limit := 4
		if input[0] == 'U' {
			limit = 8
		}
		index := 1
		for index < len(input) && index <= limit && isHex(input[index]) {
			index++
		}
		if index == 1 {
			return input[:1], 1
		}
		value, _ := strconv.ParseUint(input[1:index], 16, 32)
		return string(rune(value)), index
	}
	r, size := utf8.DecodeRuneInString(input)
	if r == utf8.RuneError && size == 1 {
		return input[:1], 1
	}
	return input[:size], size
}

func (l *Lexer) scanQuotedIdentifier(base int, quote byte) error {
	start := l.offset
	l.offset++
	var value strings.Builder
	for l.offset < len(l.input) {
		c := l.input[l.offset]
		if c == quote {
			if l.peek(1) == quote {
				value.WriteByte(quote)
				l.offset += 2
				continue
			}
			l.offset++
			token := Token{
				Kind:   TokenIdentifier,
				Text:   l.input[start:l.offset],
				Value:  value.String(),
				Quoted: true,
			}
			l.emitToken(base, token, start, l.offset)
			return nil
		}
		r, size := utf8.DecodeRuneInString(l.input[l.offset:])
		if r == utf8.RuneError && size == 1 {
			return l.errorf(l.offset, "invalid UTF-8 in quoted identifier")
		}
		value.WriteString(l.input[l.offset : l.offset+size])
		l.offset += size
	}
	return l.errorf(start, "unterminated quoted identifier")
}

func (l *Lexer) scanBracketIdentifier(base int) error {
	start := l.offset
	l.offset++
	var value strings.Builder
	for l.offset < len(l.input) {
		if l.input[l.offset] == ']' {
			if l.peek(1) == ']' {
				value.WriteByte(']')
				l.offset += 2
				continue
			}
			l.offset++
			token := Token{
				Kind:   TokenIdentifier,
				Text:   l.input[start:l.offset],
				Value:  value.String(),
				Quoted: true,
			}
			l.emitToken(base, token, start, l.offset)
			return nil
		}
		r, size := utf8.DecodeRuneInString(l.input[l.offset:])
		if r == utf8.RuneError && size == 1 {
			return l.errorf(l.offset, "invalid UTF-8 in bracket identifier")
		}
		value.WriteString(l.input[l.offset : l.offset+size])
		l.offset += size
	}
	return l.errorf(start, "unterminated bracket identifier")
}

func (l *Lexer) scanDollarConstruct(base int) error {
	start := l.offset
	if isDigit(l.peek(1)) {
		l.offset += 2
		for isDigit(l.peek(0)) {
			l.offset++
		}
		l.emit(base, TokenPlaceholder, start, l.offset, l.input[start:l.offset], l.input[start:l.offset])
		return nil
	}

	tagEnd := l.offset + 1
	if tagEnd < len(l.input) && l.input[tagEnd] != '$' {
		r, size := utf8.DecodeRuneInString(l.input[tagEnd:])
		if r == utf8.RuneError && size == 1 {
			return l.errorf(tagEnd, "invalid UTF-8 in dollar-quote tag")
		}
		if !isIdentifierStart(r) {
			l.scanOperator(base)
			return nil
		}
		tagEnd += size
		for tagEnd < len(l.input) {
			r, size = utf8.DecodeRuneInString(l.input[tagEnd:])
			if r == utf8.RuneError && size == 1 {
				return l.errorf(tagEnd, "invalid UTF-8 in dollar-quote tag")
			}
			if !isIdentifierPart(r) || r == '$' {
				break
			}
			tagEnd += size
		}
	}
	if tagEnd >= len(l.input) || l.input[tagEnd] != '$' {
		l.scanOperator(base)
		return nil
	}
	delimiter := l.input[start : tagEnd+1]
	contentStart := tagEnd + 1
	closeOffset := strings.Index(l.input[contentStart:], delimiter)
	if closeOffset < 0 {
		return l.errorf(start, "unterminated dollar-quoted string with delimiter %q", delimiter)
	}
	closeOffset += contentStart
	end := closeOffset + len(delimiter)
	if !utf8.ValidString(l.input[contentStart:closeOffset]) {
		return l.errorf(contentStart, "invalid UTF-8 in dollar-quoted string")
	}
	token := Token{
		Kind:  TokenString,
		Text:  l.input[start:end],
		Value: l.input[contentStart:closeOffset],
	}
	l.emitToken(base, token, start, end)
	l.offset = end
	return nil
}

func (l *Lexer) scanQuestionPlaceholder(base int) {
	start := l.offset
	l.offset++
	if l.config.Dialect == DialectSQLite {
		for isDigit(l.peek(0)) {
			l.offset++
		}
	}
	l.emit(base, TokenPlaceholder, start, l.offset, l.input[start:l.offset], l.input[start:l.offset])
}

func (l *Lexer) scanSQLiteParameter(base int, prefix byte) error {
	start := l.offset
	l.offset++
	for l.offset < len(l.input) {
		r, size := utf8.DecodeRuneInString(l.input[l.offset:])
		if r == utf8.RuneError && size == 1 {
			return l.errorf(l.offset, "invalid UTF-8 in SQLite parameter")
		}
		if !isIdentifierPart(r) || r == '$' {
			break
		}
		l.offset += size
	}
	l.emit(base, TokenPlaceholder, start, l.offset, l.input[start:l.offset], l.input[start:l.offset])
	return nil
}

func (l *Lexer) scanWord(base int) error {
	start := l.offset
	r, size := utf8.DecodeRuneInString(l.input[l.offset:])
	if r == utf8.RuneError && size == 1 {
		return l.errorf(l.offset, "invalid UTF-8 in identifier")
	}
	l.offset += size
	for l.offset < len(l.input) {
		r, nextSize := utf8.DecodeRuneInString(l.input[l.offset:])
		if r == utf8.RuneError && nextSize == 1 {
			return l.errorf(l.offset, "invalid UTF-8 in identifier")
		}
		if !isIdentifierPart(r) {
			break
		}
		l.offset += nextSize
	}
	text := l.input[start:l.offset]
	lower := strings.ToLower(text)
	kind := TokenIdentifier
	value := lower
	if _, ok := keywords[lower]; ok {
		kind = TokenKeyword
		value = strings.ToUpper(text)
	}
	l.emit(base, kind, start, l.offset, text, value)
	return nil
}

func (l *Lexer) scanNumber(base int) error {
	start := l.offset
	if l.peek(0) == '0' && (l.peek(1) == 'x' || l.peek(1) == 'X') {
		l.offset += 2
		digitStart := l.offset
		for isHex(l.peek(0)) {
			l.offset++
		}
		if l.offset == digitStart {
			return l.errorf(start, "hex literal has no digits")
		}
		l.emit(base, TokenNumber, start, l.offset, l.input[start:l.offset], strings.ToLower(l.input[start:l.offset]))
		return nil
	}
	if l.peek(0) == '0' && (l.peek(1) == 'b' || l.peek(1) == 'B') && l.config.Dialect == DialectMySQL {
		l.offset += 2
		digitStart := l.offset
		for l.peek(0) == '0' || l.peek(0) == '1' {
			l.offset++
		}
		if l.offset == digitStart {
			return l.errorf(start, "binary literal has no digits")
		}
		l.emit(base, TokenNumber, start, l.offset, l.input[start:l.offset], strings.ToLower(l.input[start:l.offset]))
		return nil
	}

	for isDigit(l.peek(0)) {
		l.offset++
	}
	if l.peek(0) == '.' {
		l.offset++
		for isDigit(l.peek(0)) {
			l.offset++
		}
	}
	if l.peek(0) == 'e' || l.peek(0) == 'E' {
		index := l.offset + 1
		if index < len(l.input) && (l.input[index] == '+' || l.input[index] == '-') {
			index++
		}
		if index < len(l.input) && isDigit(l.input[index]) {
			l.offset = index + 1
			for isDigit(l.peek(0)) {
				l.offset++
			}
		}
	}
	l.emit(base, TokenNumber, start, l.offset, l.input[start:l.offset], strings.ToLower(l.input[start:l.offset]))
	return nil
}

func (l *Lexer) startsMySQLDigitIdentifier() bool {
	index := l.offset
	if index+2 < len(l.input) && l.input[index] == '0' && (l.input[index+1] == 'x' || l.input[index+1] == 'X') {
		if isHex(l.input[index+2]) {
			return false
		}
	}
	if index+2 < len(l.input) && l.input[index] == '0' && (l.input[index+1] == 'b' || l.input[index+1] == 'B') {
		if l.input[index+2] == '0' || l.input[index+2] == '1' {
			return false
		}
	}
	for index < len(l.input) && isDigit(l.input[index]) {
		index++
	}
	if index >= len(l.input) {
		return false
	}
	next := l.input[index]
	if next == '.' {
		return false
	}
	if next == 'e' || next == 'E' {
		exponent := index + 1
		if exponent < len(l.input) && (l.input[exponent] == '+' || l.input[exponent] == '-') {
			exponent++
		}
		if exponent < len(l.input) && isDigit(l.input[exponent]) {
			for exponent < len(l.input) && isDigit(l.input[exponent]) {
				exponent++
			}
			if exponent >= len(l.input) {
				return false
			}
			r, size := utf8.DecodeRuneInString(l.input[exponent:])
			return r != utf8.RuneError && size != 1 && isIdentifierPart(r)
		}
	}
	r, size := utf8.DecodeRuneInString(l.input[index:])
	if r == utf8.RuneError && size == 1 {
		return false
	}
	return isIdentifierPart(r)
}

func (l *Lexer) scanOperator(base int) {
	start := l.offset
	for l.offset < len(l.input) && isOperatorByte(l.input[l.offset]) {
		if l.input[l.offset] == '/' && l.peek(1) == '*' {
			break
		}
		if l.input[l.offset] == '-' && l.peek(1) == '-' && l.lineCommentStarts() {
			break
		}
		l.offset++
	}
	if l.offset == start {
		l.offset++
	}
	text := l.input[start:l.offset]
	l.emit(base, TokenOperator, start, l.offset, text, text)
}

func isSQLSpace(c byte) bool {
	switch c {
	case ' ', '\t', '\n', '\r', '\f', '\v':
		return true
	default:
		return false
	}
}

func isASCIILetter(c byte) bool {
	return c >= 'A' && c <= 'Z' || c >= 'a' && c <= 'z'
}

func isDigit(c byte) bool {
	return c >= '0' && c <= '9'
}

func isHex(c byte) bool {
	return isDigit(c) || c >= 'a' && c <= 'f' || c >= 'A' && c <= 'F'
}

func isIdentifierStartByte(c byte) bool {
	return isASCIILetter(c) || c == '_' || c >= 0x80
}

func isIdentifierStart(r rune) bool {
	return r == '_' || unicode.IsLetter(r) || r >= 0x80
}

func isParameterStart(r rune) bool {
	return isIdentifierPart(r) && r != '$'
}

func isIdentifierPart(r rune) bool {
	return r == '_' || r == '$' || unicode.IsLetter(r) || unicode.IsDigit(r) || r >= 0x80
}

func isOperatorByte(c byte) bool {
	switch c {
	case '+', '-', '*', '/', '<', '>', '=', '~', '!', '@', '#', '%', '^', '&', '|', ':', '?', '\\', '$':
		return true
	default:
		return false
	}
}

var keywords = func() map[string]struct{} {
	words := strings.Fields(`
		ABORT ACTION ADD AFTER ALL ALTER ALWAYS ANALYZE AND AS ASC ATTACH
		AUTOINCREMENT BEFORE BEGIN BETWEEN BY CASCADE CASE CAST CHECK COLLATE
		COLUMN COMMIT CONFLICT CONSTRAINT CREATE CROSS CURRENT CURRENT_DATE
		CURRENT_TIME CURRENT_TIMESTAMP DATABASE DEFAULT DEFERRABLE DEFERRED DELETE
		DESC DETACH DISTINCT DO DROP EACH ELSE END ESCAPE EXCEPT EXCLUDE
		EXCLUSIVE EXISTS EXPLAIN FAIL FALSE FETCH FILTER FIRST FOLLOWING FOR
		FOREIGN FROM FULL GENERATED GLOB GROUP GROUPS HAVING IF IGNORE ILIKE
		IMMEDIATE IN INDEX INDEXED INNER INSERT INSTEAD INTERSECT INTO IS
		ISNULL JOIN KEY LAST LATERAL LEFT LIKE LIMIT LOCKED MATCH MATERIALIZED
		NATURAL NO NOT NOTHING NOTNULL NULL OF OFFSET ON OR ORDER OTHERS OUTER
		OVER PARTITION PLAN PRAGMA PRIMARY QUERY RAISE RANGE RECURSIVE
		REFERENCES REGEXP REINDEX RELEASE RENAME REPLACE RESTRICT RETURNING
		RIGHT ROLLBACK ROW ROWS SAVEPOINT SELECT SET SHARE SKIP TABLE TEMP
		TEMPORARY THEN TIES TO TRANSACTION TRIGGER TRUE UNBOUNDED UNION UNIQUE
		UPDATE USING VACUUM VALUES VIEW VIRTUAL WHEN WHERE WINDOW WITH WITHOUT
	`)
	result := make(map[string]struct{}, len(words))
	for _, word := range words {
		result[strings.ToLower(word)] = struct{}{}
	}
	return result
}()
