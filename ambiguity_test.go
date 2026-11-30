package sqlguard

import "testing"

func TestDialectAmbiguityDetection(t *testing.T) {
	tests := []struct {
		name      string
		query     string
		opts      []Option
		ambiguous bool
	}{
		{
			name:      "double quote is identifier versus string",
			query:     `SELECT "active" FROM flags`,
			ambiguous: true,
		},
		{
			name:      "versioned conditional comment",
			query:     `SELECT 1 /*!50000 UNION SELECT 2*/`,
			ambiguous: true,
		},
		{
			name:      "nested comment closure difference",
			query:     `SELECT 1 /* a /* b */ ; DROP TABLE users; -- */`,
			ambiguous: true,
		},
		{
			name:      "dollar quoted string",
			query:     `SELECT $tag$body$tag$`,
			ambiguous: true,
		},
		{
			name:      "backslash swallowed quote",
			query:     `SELECT 'a\' OR 1=1 -- '`,
			ambiguous: true,
		},
		{
			name:      "tight double dash",
			query:     `SELECT 1 --1`,
			ambiguous: true,
		},
		{
			name:      "common plain query",
			query:     `SELECT id, name FROM users WHERE id = 42`,
			ambiguous: false,
		},
		{
			name:      "common block comment",
			query:     `SELECT id /* projection */ FROM users`,
			ambiguous: false,
		},
		{
			name:      "both dialects reject",
			query:     `SELECT 'unterminated`,
			ambiguous: false,
		},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			result, err := DetectDialectAmbiguity(test.query, test.opts...)
			if err != nil {
				t.Fatal(err)
			}
			if result.Ambiguous != test.ambiguous {
				t.Fatalf("ambiguous = %v, want %v; result = %#v", result.Ambiguous, test.ambiguous, result)
			}
			if test.ambiguous && len(result.Divergences) == 0 {
				t.Fatalf("no divergence details: %#v", result)
			}
		})
	}
}

func TestAnalyzeUndeclaredDialectFailsClosed(t *testing.T) {
	result, err := Analyze(`SELECT "active" FROM flags`, Config{})
	if err != nil {
		t.Fatal(err)
	}
	if result.Safe || !hasFinding(ValidationResult{Findings: result.Findings}, CodeDialectAmbiguity) {
		t.Fatalf("undeclared ambiguous query was accepted: %#v", result)
	}
}

func TestAnalyzeUndeclaredDialectReportsOneSidedParse(t *testing.T) {
	result, err := Analyze("SELECT `x` FROM `t`", Config{})
	if err != nil {
		t.Fatal(err)
	}
	if result.Safe || !hasFinding(ValidationResult{Findings: result.Findings}, CodeDialectAmbiguity) {
		t.Fatalf("one-sided dialect parse was not reported: %#v", result)
	}
}

func TestAnalyzeConcreteDialect(t *testing.T) {
	legal, err := Analyze(`SELECT id FROM users WHERE id = 42`, Config{Dialect: PostgreSQL})
	if err != nil {
		t.Fatal(err)
	}
	if !legal.Safe {
		t.Fatalf("legal query rejected: %#v", legal)
	}

	conditional, err := Analyze(`SELECT 1 /*!50000 UNION SELECT 2*/`, Config{Dialect: MySQL, MySQLVersion: 80000})
	if err != nil {
		t.Fatal(err)
	}
	if conditional.Safe || !hasFinding(ValidationResult{Findings: conditional.Findings}, CodeUnionQuery) {
		t.Fatalf("conditional UNION was not detected: %#v", conditional)
	}

	stacked, err := Analyze(`SELECT 1; DROP TABLE users`, Config{Dialect: PostgreSQL})
	if err != nil {
		t.Fatal(err)
	}
	if stacked.Safe || !hasFinding(ValidationResult{Findings: stacked.Findings}, CodeStackedStatement) {
		t.Fatalf("stacked statement was not detected: %#v", stacked)
	}

	tautology, err := Analyze(`SELECT id FROM users WHERE tenant = 1 OR 1=1`, Config{Dialect: PostgreSQL})
	if err != nil {
		t.Fatal(err)
	}
	if tautology.Safe || !hasFinding(ValidationResult{Findings: tautology.Findings}, CodeTautology) {
		t.Fatalf("tautology was not detected: %#v", tautology)
	}
}
