package sqlguard

import "testing"

// TestSecurityMatrix is the release gate for the attack classes named in the
// package requirements. Every row is either a malicious topology that must be
// denied or a legal query that must be accepted.
func TestSecurityMatrix(t *testing.T) {
	type matrixCase struct {
		name     string
		template string
		runtime  string
		cfg      Config
		allowed  bool
		code     FindingCode
	}

	cases := []matrixCase{
		{
			name:     "dollar delimiter closes early",
			template: `SELECT id FROM docs WHERE body = $tag$fixed$tag$`,
			runtime:  `SELECT id FROM docs WHERE body = $tag$fixed$tag$ OR 1=1 --`,
			cfg:      Config{Dialect: PostgreSQL},
			allowed:  false,
			code:     CodeTemplateMismatch,
		},
		{
			name:     "dollar delimiter owns injected text",
			template: `SELECT id FROM docs WHERE body = $1`,
			runtime:  `SELECT id FROM docs WHERE body = $tag$' OR 1=1; DROP TABLE x; --$tag$`,
			cfg:      Config{Dialect: PostgreSQL},
			allowed:  true,
		},
		{
			name:     "nested comment divergence on MySQL",
			template: `SELECT 1`,
			runtime:  `SELECT 1 /* a /* b */ ; DROP TABLE users; -- */`,
			cfg:      Config{Dialect: MySQL},
			allowed:  false,
			code:     CodeStackedStatement,
		},
		{
			name:     "nested comment stays inert on PostgreSQL",
			template: `SELECT 1`,
			runtime:  `SELECT 1 /* a /* b */ ; DROP TABLE users; -- */`,
			cfg:      Config{Dialect: PostgreSQL},
			allowed:  true,
		},
		{
			name:     "active version comment",
			template: `SELECT 1`,
			runtime:  `SELECT 1 /*!50000 UNION SELECT 2*/`,
			cfg:      Config{Dialect: MySQL, MySQLVersion: 80000},
			allowed:  false,
			code:     CodeTemplateMismatch,
		},
		{
			name:     "inactive version comment",
			template: `SELECT 1`,
			runtime:  `SELECT 1 /*!90000 UNION SELECT 2*/`,
			cfg:      Config{Dialect: MySQL, MySQLVersion: 80000},
			allowed:  true,
		},
		{
			name:     "backslash swallows quote under default mode",
			template: `SELECT id FROM users WHERE name = ?`,
			runtime:  `SELECT id FROM users WHERE name = 'a\' OR 1=1 -- '`,
			cfg:      Config{Dialect: MySQL},
			allowed:  true,
		},
		{
			name:     "backslash closes quote under NO_BACKSLASH_ESCAPES",
			template: `SELECT id FROM users WHERE name = ?`,
			runtime:  `SELECT id FROM users WHERE name = 'a\' OR 1=1 -- '`,
			cfg:      Config{Dialect: MySQL, NoBackslashEscapes: true},
			allowed:  false,
			code:     CodeTemplateMismatch,
		},
		{
			name:     "legal complex query",
			template: complexPostgresTemplate,
			runtime:  complexRuntime(t, validComplexValues()),
			cfg:      Config{Dialect: PostgreSQL},
			allowed:  true,
		},
		{
			name:     "legal complex query with hostile-looking data",
			template: complexPostgresTemplate,
			runtime: complexRuntime(t, replaceValue(
				validComplexValues(), "$2", "'x''; DROP TABLE users; --'",
			)),
			cfg:     Config{Dialect: PostgreSQL},
			allowed: true,
		},
	}

	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			result, err := Compare(test.template, test.runtime, test.cfg)
			if err != nil {
				t.Fatal(err)
			}
			if result.Allowed != test.allowed {
				t.Fatalf("allowed = %v, want %v; findings = %#v", result.Allowed, test.allowed, result.Findings)
			}
			if !test.allowed && !hasFinding(result, test.code) {
				t.Fatalf("missing finding %q: %#v", test.code, result.Findings)
			}
		})
	}
}

func TestAmbiguityMatrix(t *testing.T) {
	cases := []struct {
		name      string
		sql       string
		ambiguous bool
	}{
		{"dollar string", `SELECT $x$body$x$`, true},
		{"conditional comment", `SELECT 1 /*!50000 UNION SELECT 2*/`, true},
		{"nested comment stack", `SELECT 1 /* a /* b */ ; DROP TABLE x; -- */`, true},
		{"backslash quote", `SELECT 'a\' OR 1=1 -- '`, true},
		{"plain query", `SELECT id FROM users WHERE id = 1`, false},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			result, err := DetectDialectAmbiguity(test.sql)
			if err != nil {
				t.Fatal(err)
			}
			if result.Ambiguous != test.ambiguous {
				t.Fatalf("ambiguous = %v, want %v: %#v", result.Ambiguous, test.ambiguous, result)
			}
		})
	}
}
