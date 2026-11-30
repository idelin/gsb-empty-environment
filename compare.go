package sqlguard

import (
	"fmt"
)

// FindingCode is a stable, machine-readable validation result.
type FindingCode string

const (
	CodeLexError         FindingCode = "lex_error"
	CodeSyntaxError      FindingCode = "syntax_error"
	CodeTemplateMismatch FindingCode = "template_mismatch"
	CodeStackedStatement FindingCode = "stacked_statement"
	CodeEmptyQuery       FindingCode = "empty_query"
	CodeUnknownTemplate  FindingCode = "unknown_template"
	CodeDialectAmbiguity FindingCode = "dialect_ambiguity"
	CodeUnionQuery       FindingCode = "union_query"
	CodeTautology        FindingCode = "tautology"
)

// Finding explains why a query was rejected.
type Finding struct {
	Code      FindingCode `json:"code"`
	Message   string      `json:"message"`
	Statement int         `json:"statement,omitempty"`
	Token     int         `json:"token,omitempty"`
	Offset    int         `json:"offset,omitempty"`
}

// ValidationResult is the policy decision for one runtime query.
type ValidationResult struct {
	Allowed  bool      `json:"allowed"`
	Findings []Finding `json:"findings,omitempty"`
}

// Rejected is the inverse of Allowed and is convenient in guards.
func (r ValidationResult) Rejected() bool {
	return !r.Allowed
}

func accepted() ValidationResult {
	return ValidationResult{Allowed: true}
}

func rejected(findings ...Finding) ValidationResult {
	return ValidationResult{Allowed: false, Findings: findings}
}

// Compare validates runtimeSQL against the AST skeleton of templateSQL.
// Template errors are returned as errors; malformed runtime input is a denied
// ValidationResult so proxy code can fail closed without treating untrusted
// input as an internal error.
func Compare(templateSQL, runtimeSQL string, cfg Config) (ValidationResult, error) {
	template, err := compileTemplate("", templateSQL, cfg)
	if err != nil {
		return ValidationResult{}, err
	}
	return template.Check(runtimeSQL), nil
}

// ValidateQuery is an option-based comparison helper.
func ValidateQuery(templateSQL, runtimeSQL string, dialect Dialect, opts ...Option) (ValidationResult, error) {
	config, err := resolveConfig(dialect, opts)
	if err != nil {
		return ValidationResult{}, err
	}
	return Compare(templateSQL, runtimeSQL, config)
}

// ValidateTemplate is an alias for Compare.
func ValidateTemplate(templateSQL, runtimeSQL string, cfg Config) (ValidationResult, error) {
	return Compare(templateSQL, runtimeSQL, cfg)
}

// Template is an immutable, precompiled parameterized query skeleton.
type Template struct {
	Name     string
	SQL      string
	Config   Config
	Parsed   *ParsedQuery
	Skeleton *Skeleton
}

func compileTemplate(name, sql string, cfg Config) (*Template, error) {
	config, err := resolveConfigValue(cfg, nil)
	if err != nil {
		return nil, err
	}
	parsed, err := ParseWithConfig(sql, config)
	if err != nil {
		return nil, fmt.Errorf("sqlguard: invalid template %q: %w", name, err)
	}
	if len(parsed.Statements) == 0 {
		return nil, fmt.Errorf("sqlguard: template %q is empty", name)
	}
	if len(parsed.Statements) != 1 {
		return nil, fmt.Errorf("sqlguard: template %q must contain exactly one statement", name)
	}
	return &Template{
		Name:     name,
		SQL:      sql,
		Config:   config,
		Parsed:   parsed,
		Skeleton: parsed.Skeleton(),
	}, nil
}

// CompileTemplate precompiles a template for repeated checks.
func CompileTemplate(name, sql string, cfg Config) (*Template, error) {
	return compileTemplate(name, sql, cfg)
}

func (t *Template) clone() *Template {
	if t == nil {
		return nil
	}
	clone := *t
	if t.Parsed != nil {
		parsed := *t.Parsed
		parsed.Statements = make([]Statement, len(t.Parsed.Statements))
		for index, statement := range t.Parsed.Statements {
			parsed.Statements[index] = statement
			parsed.Statements[index].Tokens = append([]Token(nil), statement.Tokens...)
			parsed.Statements[index].Clauses = append([]Clause(nil), statement.Clauses...)
		}
		clone.Parsed = &parsed
	}
	if t.Skeleton != nil {
		skeleton := Skeleton{Statements: make([]StatementSkeleton, len(t.Skeleton.Statements))}
		for index, statement := range t.Skeleton.Statements {
			skeleton.Statements[index] = statement
			skeleton.Statements[index].Tokens = append([]SkeletonToken(nil), statement.Tokens...)
		}
		clone.Skeleton = &skeleton
	}
	return &clone
}

// Check compares a runtime query with t's immutable AST skeleton.
func (t *Template) Check(runtimeSQL string) ValidationResult {
	if t == nil || t.Parsed == nil {
		return rejected(Finding{
			Code:    CodeTemplateMismatch,
			Message: "template is not compiled",
		})
	}
	runtime, err := ParseWithConfig(runtimeSQL, t.Config)
	if err != nil {
		return validationParseFailure(err)
	}
	return compareParsed(t.Parsed, runtime)
}

func validationParseFailure(err error) ValidationResult {
	switch typed := err.(type) {
	case *LexError:
		return rejected(Finding{
			Code:    CodeLexError,
			Message: typed.Message,
			Offset:  typed.Offset,
		})
	case *SyntaxError:
		return rejected(Finding{
			Code:    CodeSyntaxError,
			Message: typed.Message,
			Offset:  typed.Offset,
		})
	default:
		return rejected(Finding{
			Code:    CodeLexError,
			Message: err.Error(),
		})
	}
}

func compareParsed(template, runtime *ParsedQuery) ValidationResult {
	if len(runtime.Statements) == 0 {
		return rejected(Finding{
			Code:    CodeEmptyQuery,
			Message: "runtime query contains no statement",
		})
	}
	if len(runtime.Statements) > len(template.Statements) {
		return rejected(Finding{
			Code:      CodeStackedStatement,
			Message:   fmt.Sprintf("runtime query has %d statements; template has %d", len(runtime.Statements), len(template.Statements)),
			Statement: len(template.Statements),
		})
	}
	if len(runtime.Statements) != len(template.Statements) {
		return rejected(Finding{
			Code:    CodeTemplateMismatch,
			Message: fmt.Sprintf("runtime query has %d statements; template has %d", len(runtime.Statements), len(template.Statements)),
		})
	}

	for statementIndex := range template.Statements {
		templateStatement := template.Statements[statementIndex]
		runtimeStatement := runtime.Statements[statementIndex]
		if templateStatement.Kind != runtimeStatement.Kind {
			return rejected(Finding{
				Code:      CodeTemplateMismatch,
				Message:   fmt.Sprintf("statement kind %q does not match template kind %q", runtimeStatement.Kind, templateStatement.Kind),
				Statement: statementIndex,
			})
		}
		if finding, ok := compareTokens(templateStatement.Tokens, runtimeStatement.Tokens, statementIndex); !ok {
			return rejected(finding)
		}
	}
	return accepted()
}

func compareTokens(template, runtime []Token, statementIndex int) (Finding, bool) {
	templateIndex := 0
	runtimeIndex := 0
	for templateIndex < len(template) {
		expected := template[templateIndex]
		if expected.Kind == TokenPlaceholder {
			consumed, ok := matchSingleValue(runtime, runtimeIndex)
			if !ok {
				return mismatchFinding(templateIndex, runtimeIndex, expected, tokenAt(runtime, runtimeIndex), statementIndex), false
			}
			templateIndex++
			runtimeIndex += consumed
			continue
		}
		if runtimeIndex >= len(runtime) {
			return mismatchFinding(templateIndex, runtimeIndex, expected, Token{}, statementIndex), false
		}
		actual := runtime[runtimeIndex]
		if !expected.sameStructure(actual) {
			return mismatchFinding(templateIndex, runtimeIndex, expected, actual, statementIndex), false
		}
		templateIndex++
		runtimeIndex++
	}
	if runtimeIndex != len(runtime) {
		expected := Token{Kind: TokenPunctuation, Value: "<end of statement>"}
		return mismatchFinding(templateIndex, runtimeIndex, expected, runtime[runtimeIndex], statementIndex), false
	}
	return Finding{}, true
}

func matchSingleValue(runtime []Token, index int) (int, bool) {
	if index >= len(runtime) {
		return 0, false
	}
	token := runtime[index]
	if token.Kind == TokenPlaceholder || token.IsLiteral() {
		return 1, true
	}
	if (token.Kind == TokenOperator && (token.Value == "-" || token.Value == "+")) && index+1 < len(runtime) {
		next := runtime[index+1]
		if next.Kind == TokenNumber {
			return 2, true
		}
	}
	return 0, false
}

func tokenAt(tokens []Token, index int) Token {
	if index < 0 || index >= len(tokens) {
		return Token{}
	}
	return tokens[index]
}

func mismatchFinding(templateIndex, runtimeIndex int, expected, actual Token, statementIndex int) Finding {
	message := ""
	if actual.Kind == "" {
		message = fmt.Sprintf("statement ended before template token %d (%s)", templateIndex, tokenSummary(expected))
	} else {
		message = fmt.Sprintf("token %d is %s; template requires %s", runtimeIndex, tokenSummary(actual), tokenSummary(expected))
	}
	return Finding{
		Code:      CodeTemplateMismatch,
		Message:   message,
		Statement: statementIndex,
		Token:     runtimeIndex,
		Offset:    actual.Start,
	}
}
