package sqlguard

import (
	"fmt"
	"strings"
)

// StatementKind identifies the leading command of a parsed statement.
type StatementKind string

const (
	StatementUnknown  StatementKind = "unknown"
	StatementSelect   StatementKind = "select"
	StatementInsert   StatementKind = "insert"
	StatementUpdate   StatementKind = "update"
	StatementDelete   StatementKind = "delete"
	StatementReplace  StatementKind = "replace"
	StatementWith     StatementKind = "with"
	StatementCreate   StatementKind = "create"
	StatementAlter    StatementKind = "alter"
	StatementDrop     StatementKind = "drop"
	StatementPRAGMA   StatementKind = "pragma"
	StatementAttach   StatementKind = "attach"
	StatementDetach   StatementKind = "detach"
	StatementAnalyze  StatementKind = "analyze"
	StatementVacuum   StatementKind = "vacuum"
	StatementBegin    StatementKind = "begin"
	StatementCommit   StatementKind = "commit"
	StatementRollback StatementKind = "rollback"
)

// Clause is a top-level clause marker in a statement.
type Clause struct {
	Kind       string
	TokenIndex int
}

// Statement is a structurally parsed SQL statement. Tokens excludes comments
// and semicolons.
type Statement struct {
	Kind    StatementKind
	Clauses []Clause
	Tokens  []Token
	Start   int
	End     int
}

// HasKeyword reports whether a top-level keyword appears in the statement.
func (s Statement) HasKeyword(keyword string) bool {
	for _, clause := range s.Clauses {
		if strings.EqualFold(clause.Kind, keyword) {
			return true
		}
	}
	return false
}

// ParsedQuery is the structural representation used for template checks.
type ParsedQuery struct {
	Dialect    Dialect
	Config     Config
	Statements []Statement
}

// SkeletonToken is a position-free structural token.
type SkeletonToken struct {
	Kind        TokenKind
	Value       string
	Prefix      string
	Quoted      bool
	Placeholder bool
}

// StatementSkeleton is the structural token sequence of one statement.
type StatementSkeleton struct {
	Kind   StatementKind
	Tokens []SkeletonToken
}

// Skeleton is an AST skeleton suitable for template registration and
// structural isomorphism checks.
type Skeleton struct {
	Statements []StatementSkeleton
}

// Skeleton returns a position-free copy of the parsed structure.
func (p *ParsedQuery) Skeleton() *Skeleton {
	if p == nil {
		return nil
	}
	skeleton := &Skeleton{Statements: make([]StatementSkeleton, 0, len(p.Statements))}
	for _, statement := range p.Statements {
		item := StatementSkeleton{
			Kind:   statement.Kind,
			Tokens: make([]SkeletonToken, 0, len(statement.Tokens)),
		}
		for _, token := range statement.Tokens {
			item.Tokens = append(item.Tokens, SkeletonToken{
				Kind:        token.Kind,
				Value:       token.Value,
				Prefix:      token.Prefix,
				Quoted:      token.Quoted,
				Placeholder: token.Kind == TokenPlaceholder,
			})
		}
		skeleton.Statements = append(skeleton.Statements, item)
	}
	return skeleton
}

// Parse lexes and structurally parses a query.
func Parse(query string, dialect Dialect, opts ...Option) (*ParsedQuery, error) {
	config, err := resolveConfig(dialect, opts)
	if err != nil {
		return nil, err
	}
	return ParseWithConfig(query, config)
}

// ParseWithConfig lexes and structurally parses a query using cfg.
func ParseWithConfig(query string, cfg Config) (*ParsedQuery, error) {
	config, err := resolveConfigValue(cfg, nil)
	if err != nil {
		return nil, err
	}
	tokens, err := normalize(query, config)
	if err != nil {
		return nil, err
	}

	parsed := &ParsedQuery{Dialect: config.Dialect, Config: config}
	current := make([]Token, 0, len(tokens))
	depth := 0
	for _, token := range tokens {
		if token.Kind == TokenPunctuation {
			switch token.Value {
			case "(":
				depth++
			case ")":
				if depth == 0 {
					return nil, &SyntaxError{Offset: token.Start, Message: "unmatched closing parenthesis"}
				}
				depth--
			}
		}
		if token.Kind == TokenSemicolon {
			if depth != 0 {
				return nil, &SyntaxError{Offset: token.Start, Message: "statement separator inside parentheses"}
			}
			if len(current) > 0 {
				parsed.Statements = append(parsed.Statements, buildStatement(current))
				current = make([]Token, 0, len(tokens))
			}
			continue
		}
		current = append(current, token)
	}
	if depth != 0 {
		offset := len(query)
		if len(tokens) > 0 {
			offset = tokens[len(tokens)-1].End
		}
		return nil, &SyntaxError{Offset: offset, Message: "unclosed parenthesis"}
	}
	if len(current) > 0 {
		parsed.Statements = append(parsed.Statements, buildStatement(current))
	}
	return parsed, nil
}

func buildStatement(tokens []Token) Statement {
	statement := Statement{
		Kind:   statementKind(tokens),
		Tokens: tokens,
		Start:  tokens[0].Start,
		End:    tokens[len(tokens)-1].End,
	}
	depth := 0
	for index, token := range tokens {
		if token.Kind == TokenPunctuation {
			switch token.Value {
			case "(":
				depth++
			case ")":
				depth--
			}
			continue
		}
		if depth != 0 || token.Kind != TokenKeyword {
			continue
		}
		clause, ok := clauseAt(tokens, index)
		if ok {
			statement.Clauses = append(statement.Clauses, Clause{Kind: clause, TokenIndex: index})
		}
	}
	return statement
}

func statementKind(tokens []Token) StatementKind {
	if len(tokens) == 0 {
		return StatementUnknown
	}
	first := tokens[0]
	if first.Kind != TokenKeyword {
		return StatementUnknown
	}
	switch strings.ToUpper(first.Value) {
	case "SELECT":
		return StatementSelect
	case "INSERT":
		return StatementInsert
	case "UPDATE":
		return StatementUpdate
	case "DELETE":
		return StatementDelete
	case "REPLACE":
		return StatementReplace
	case "WITH":
		return StatementWith
	case "CREATE":
		return StatementCreate
	case "ALTER":
		return StatementAlter
	case "DROP":
		return StatementDrop
	case "PRAGMA":
		return StatementPRAGMA
	case "ATTACH":
		return StatementAttach
	case "DETACH":
		return StatementDetach
	case "ANALYZE":
		return StatementAnalyze
	case "VACUUM":
		return StatementVacuum
	case "BEGIN":
		return StatementBegin
	case "COMMIT":
		return StatementCommit
	case "ROLLBACK":
		return StatementRollback
	default:
		return StatementUnknown
	}
}

func clauseAt(tokens []Token, index int) (string, bool) {
	word := strings.ToUpper(tokens[index].Value)
	switch word {
	case "SELECT", "FROM", "WHERE", "HAVING", "LIMIT", "OFFSET", "RETURNING",
		"INSERT", "INTO", "VALUES", "UPDATE", "DELETE", "SET", "JOIN", "ON",
		"UNION", "INTERSECT", "EXCEPT", "WITH", "WINDOW", "LATERAL":
		return word, true
	case "LEFT", "RIGHT", "FULL", "INNER", "OUTER", "CROSS", "NATURAL":
		if index+1 < len(tokens) && strings.EqualFold(tokens[index+1].Value, "JOIN") {
			return word + " JOIN", true
		}
	case "GROUP", "ORDER", "PARTITION":
		if index+1 < len(tokens) && strings.EqualFold(tokens[index+1].Value, "BY") {
			return word + " BY", true
		}
	}
	return "", false
}

func tokenSummary(token Token) string {
	switch token.Kind {
	case TokenString:
		return fmt.Sprintf("string %q", token.Value)
	case TokenIdentifier:
		return fmt.Sprintf("identifier %q", token.Value)
	default:
		return fmt.Sprintf("%s %q", token.Kind, token.Value)
	}
}
