package sqlguard

import "fmt"

// AnalysisResult is the result of inspecting a query without a pre-registered
// template. It is useful for WAF-style screening, while template checks should
// use Guard.Check for precise structural policy.
type AnalysisResult struct {
	Safe       bool             `json:"safe"`
	Dialect    Dialect          `json:"dialect,omitempty"`
	Findings   []Finding        `json:"findings,omitempty"`
	Ambiguity  *AmbiguityResult `json:"ambiguity,omitempty"`
	Statements []StatementKind  `json:"statements,omitempty"`
}

// Analyze inspects a query. If cfg.Dialect is unspecified, PostgreSQL and
// MySQL are compared first and any divergence is reported as a lexical
// smuggling finding.
func Analyze(query string, cfg Config) (AnalysisResult, error) {
	unspecified := cfg.Dialect == DialectUnspecified
	var ambiguity *AmbiguityResult
	if unspecified {
		detected, err := DetectDialectAmbiguity(query,
			WithMySQLVersion(cfg.MySQLVersion),
			WithNoBackslashEscapes(cfg.NoBackslashEscapes),
		)
		if err != nil {
			return AnalysisResult{}, err
		}
		ambiguity = &detected
		// If both dialect parses fail, retain a parse-specific finding by
		// falling through with PostgreSQL.
		cfg.Dialect = DialectPostgreSQL
	}

	config, err := resolveConfigValue(cfg, nil)
	if err != nil {
		return AnalysisResult{}, err
	}
	parsed, err := ParseWithConfig(query, config)
	if err != nil {
		result := AnalysisResult{Dialect: config.Dialect, Ambiguity: ambiguity}
		if ambiguity != nil && ambiguity.Ambiguous {
			result.Findings = append(result.Findings, Finding{
				Code:    CodeDialectAmbiguity,
				Message: ambiguityMessage(*ambiguity),
			})
		}
		parseResult := validationParseFailure(err)
		result.Findings = append(result.Findings, parseResult.Findings...)
		return result, nil
	}

	result := AnalysisResult{
		Dialect:   config.Dialect,
		Ambiguity: ambiguity,
	}
	if ambiguity != nil && ambiguity.Ambiguous {
		result.Findings = append(result.Findings, Finding{
			Code:    CodeDialectAmbiguity,
			Message: ambiguityMessage(*ambiguity),
		})
	}
	for _, statement := range parsed.Statements {
		result.Statements = append(result.Statements, statement.Kind)
	}
	if len(parsed.Statements) > 1 {
		result.Findings = append(result.Findings, Finding{
			Code:      CodeStackedStatement,
			Message:   fmt.Sprintf("query contains %d executable statements", len(parsed.Statements)),
			Statement: 1,
		})
	}
	for statementIndex, statement := range parsed.Statements {
		if hasKeywordToken(statement.Tokens, "UNION") {
			result.Findings = append(result.Findings, Finding{
				Code:      CodeUnionQuery,
				Message:   "query contains a UNION branch",
				Statement: statementIndex,
				Offset:    firstKeywordOffset(statement.Tokens, "UNION"),
			})
		}
		if offset, ok := findTautology(statement.Tokens); ok {
			result.Findings = append(result.Findings, Finding{
				Code:      CodeTautology,
				Message:   "query contains an OR boolean-tautology branch",
				Statement: statementIndex,
				Offset:    offset,
			})
		}
	}
	result.Safe = len(result.Findings) == 0
	return result, nil
}

// AnalyzeQuery is an option-based alias for Analyze.
func AnalyzeQuery(query string, dialect Dialect, opts ...Option) (AnalysisResult, error) {
	config := Config{Dialect: dialect}
	for _, option := range opts {
		if option != nil {
			option(&config)
		}
	}
	return Analyze(query, config)
}

func ambiguityMessage(ambiguity AmbiguityResult) string {
	if len(ambiguity.Divergences) == 0 {
		return "query has different PostgreSQL and MySQL parsing semantics"
	}
	first := ambiguity.Divergences[0]
	return fmt.Sprintf("PostgreSQL sees %s but MySQL sees %s at token %d", first.PostgreSQL, first.MySQL, first.Index)
}

func hasKeywordToken(tokens []Token, keyword string) bool {
	return firstKeywordOffset(tokens, keyword) >= 0
}

func firstKeywordOffset(tokens []Token, keyword string) int {
	for _, token := range tokens {
		if token.Kind == TokenKeyword && equalFoldASCII(token.Value, keyword) {
			return token.Start
		}
	}
	return -1
}

func equalFoldASCII(left, right string) bool {
	if len(left) != len(right) {
		return false
	}
	for index := 0; index < len(left); index++ {
		a, b := left[index], right[index]
		if a >= 'a' && a <= 'z' {
			a -= 'a' - 'A'
		}
		if b >= 'a' && b <= 'z' {
			b -= 'a' - 'A'
		}
		if a != b {
			return false
		}
	}
	return true
}

func findTautology(tokens []Token) (int, bool) {
	for index := 0; index < len(tokens); index++ {
		token := tokens[index]
		if token.Kind != TokenKeyword || !equalFoldASCII(token.Value, "OR") {
			continue
		}
		if isTautologyAfterOR(tokens, index+1) {
			return token.Start, true
		}
	}
	return 0, false
}

func isTautologyAfterOR(tokens []Token, index int) bool {
	for index < len(tokens) && tokens[index].Kind == TokenPunctuation && tokens[index].Value == "(" {
		index++
	}
	if index >= len(tokens) {
		return false
	}
	if tokens[index].Kind == TokenKeyword {
		switch {
		case equalFoldASCII(tokens[index].Value, "TRUE"):
			return true
		case equalFoldASCII(tokens[index].Value, "NOT"):
			return index+1 < len(tokens) &&
				tokens[index+1].Kind == TokenKeyword &&
				equalFoldASCII(tokens[index+1].Value, "FALSE")
		}
	}
	if index+2 >= len(tokens) {
		return false
	}
	left, operator, right := tokens[index], tokens[index+1], tokens[index+2]
	if operator.Kind != TokenOperator || (operator.Value != "=" && operator.Value != "==") {
		return false
	}
	if !left.IsLiteral() || !right.IsLiteral() {
		return false
	}
	if left.Kind == TokenKeyword && (equalFoldASCII(left.Value, "NULL") || equalFoldASCII(left.Value, "UNKNOWN")) {
		return false
	}
	return left.sameStructure(right)
}
