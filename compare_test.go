package sqlguard

import (
	"strings"
	"testing"
)

const complexPostgresTemplate = `WITH recent AS (
    SELECT u.id, COUNT(*) AS n
    FROM users AS u
    JOIN events AS e ON e.user_id = u.id
    WHERE e.created_at >= $1 AND e.kind IN ($2, $3)
    GROUP BY u.id
)
SELECT r.id,
       CASE WHEN r.n > $4 THEN 'hot' ELSE 'cold' END AS bucket
FROM recent AS r
WHERE r.id NOT IN (
    SELECT blocked_id FROM blocklist WHERE tenant_id = $5
)
ORDER BY r.id DESC
LIMIT $6 OFFSET $7`

func complexRuntime(t *testing.T, values map[string]string) string {
	t.Helper()
	query := complexPostgresTemplate
	if len(values) != 7 {
		t.Fatalf("need seven values, got %d", len(values))
	}
	for key, value := range values {
		query = strings.ReplaceAll(query, key, value)
	}
	return query
}

func validComplexValues() map[string]string {
	return map[string]string{
		"$1": "'2026-01-01'",
		"$2": "'login'",
		"$3": "'purchase'",
		"$4": "10",
		"$5": "42",
		"$6": "20",
		"$7": "0",
	}
}

func TestComplexParameterizedQueryIsAccepted(t *testing.T) {
	cfg := Config{Dialect: PostgreSQL}
	result, err := Compare(complexPostgresTemplate, complexRuntime(t, validComplexValues()), cfg)
	if err != nil {
		t.Fatal(err)
	}
	if !result.Allowed {
		t.Fatalf("expected allowed, findings = %#v", result.Findings)
	}
}

func TestSingleLiteralValueMayContainSQLSyntax(t *testing.T) {
	values := validComplexValues()
	values["$2"] = "'login'' OR 1=1 -- '"
	result, err := Compare(complexPostgresTemplate, complexRuntime(t, values), Config{Dialect: PostgreSQL})
	if err != nil {
		t.Fatal(err)
	}
	if !result.Allowed {
		t.Fatalf("bound string literal should be data, findings = %#v", result.Findings)
	}
}

func TestTemplateTopologyAttacksAreRejected(t *testing.T) {
	cfg := Config{Dialect: PostgreSQL}
	tests := []struct {
		name     string
		values   map[string]string
		wantCode FindingCode
	}{
		{
			name:     "extra boolean branch",
			values:   replaceValue(validComplexValues(), "$1", "1 OR 1=1"),
			wantCode: CodeTemplateMismatch,
		},
		{
			name:     "union branch",
			values:   replaceValue(validComplexValues(), "$1", "1 UNION SELECT password FROM users"),
			wantCode: CodeTemplateMismatch,
		},
		{
			name:     "subquery at value position",
			values:   replaceValue(validComplexValues(), "$1", "(SELECT password FROM users LIMIT 1)"),
			wantCode: CodeTemplateMismatch,
		},
		{
			name:     "stacked statement",
			values:   replaceValue(validComplexValues(), "$6", "20; DROP TABLE users"),
			wantCode: CodeStackedStatement,
		},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			result, err := Compare(complexPostgresTemplate, complexRuntime(t, test.values), cfg)
			if err != nil {
				t.Fatal(err)
			}
			if result.Allowed {
				t.Fatal("attack was accepted")
			}
			if !hasFinding(result, test.wantCode) {
				t.Fatalf("code %q not in %#v", test.wantCode, result.Findings)
			}
		})
	}
}

func TestPlaceholderAcceptsSingleSignedNumber(t *testing.T) {
	result, err := Compare(
		"SELECT * FROM ledger WHERE amount = $1",
		"SELECT * FROM ledger WHERE amount = -12.5",
		Config{Dialect: PostgreSQL},
	)
	if err != nil {
		t.Fatal(err)
	}
	if !result.Allowed {
		t.Fatalf("signed number rejected: %#v", result.Findings)
	}
}

func TestPostgreSQLArraySubscriptIsLegal(t *testing.T) {
	result, err := Compare(
		"SELECT tags[$1] FROM documents WHERE id = $2",
		"SELECT tags[2] FROM documents WHERE id = 42",
		Config{Dialect: PostgreSQL},
	)
	if err != nil {
		t.Fatal(err)
	}
	if !result.Allowed {
		t.Fatalf("array subscript rejected: %#v", result.Findings)
	}
}

func TestFixedDollarQuotedStringCannotEscape(t *testing.T) {
	template := `SELECT * FROM users WHERE token = $tag$safe$tag$`
	attack := `SELECT * FROM users WHERE token = $tag$safe$tag$ OR 1=1 --`
	result, err := Compare(template, attack, Config{Dialect: PostgreSQL})
	if err != nil {
		t.Fatal(err)
	}
	if result.Allowed || !hasFinding(result, CodeTemplateMismatch) {
		t.Fatalf("dollar-quote escape accepted: %#v", result)
	}
}

func TestFixedLiteralPrefixCannotBeChanged(t *testing.T) {
	result, err := Compare(
		`SELECT id FROM t WHERE digest = X'41'`,
		`SELECT id FROM t WHERE digest = '41'`,
		Config{Dialect: MySQL},
	)
	if err != nil {
		t.Fatal(err)
	}
	if result.Allowed || !hasFinding(result, CodeTemplateMismatch) {
		t.Fatalf("literal prefix change accepted: %#v", result)
	}
}

func TestDollarQuotedBoundValueIsOneLiteral(t *testing.T) {
	template := `SELECT * FROM users WHERE id = $1`
	runtime := `SELECT * FROM users WHERE id = $tag$' OR 1=1; DROP TABLE users; --$tag$`
	result, err := Compare(template, runtime, Config{Dialect: PostgreSQL})
	if err != nil {
		t.Fatal(err)
	}
	if !result.Allowed {
		t.Fatalf("single dollar-quoted value rejected: %#v", result.Findings)
	}
}

func TestMySQLNestedCommentClosureCannotHideStackedStatement(t *testing.T) {
	template := "SELECT 1"
	runtime := `SELECT 1 /* outer /* inner */ ; DROP TABLE users; -- */`

	mysqlResult, err := Compare(template, runtime, Config{Dialect: MySQL})
	if err != nil {
		t.Fatal(err)
	}
	if mysqlResult.Allowed || !hasFinding(mysqlResult, CodeStackedStatement) {
		t.Fatalf("MySQL stacked statement accepted: %#v", mysqlResult)
	}

	pgResult, err := Compare(template, runtime, Config{Dialect: PostgreSQL})
	if err != nil {
		t.Fatal(err)
	}
	if !pgResult.Allowed {
		t.Fatalf("PostgreSQL nested comment should own all trailing input: %#v", pgResult.Findings)
	}
}

func TestMySQLConditionalCommentInjectionRespectsTargetVersion(t *testing.T) {
	template := "SELECT 1"
	runtime := "SELECT 1 /*!50000 UNION SELECT 2*/"

	result, err := Compare(template, runtime, Config{Dialect: MySQL, MySQLVersion: 80000})
	if err != nil {
		t.Fatal(err)
	}
	if result.Allowed || !hasFinding(result, CodeTemplateMismatch) {
		t.Fatalf("active conditional comment was not inspected: %#v", result)
	}

	result, err = Compare(template, runtime, Config{Dialect: MySQL, MySQLVersion: 49999})
	if err != nil {
		t.Fatal(err)
	}
	if !result.Allowed {
		t.Fatalf("inactive conditional comment should be inert: %#v", result.Findings)
	}

	result, err = Compare(template, "SELECT 1 /*!80000 ; DROP TABLE users */", Config{Dialect: MySQL, MySQLVersion: 80000})
	if err != nil {
		t.Fatal(err)
	}
	if result.Allowed || !hasFinding(result, CodeStackedStatement) {
		t.Fatalf("conditional stacked statement accepted: %#v", result)
	}
}

func TestMySQLBackslashQuotePolicy(t *testing.T) {
	template := "SELECT * FROM users WHERE name = ?"
	runtime := `SELECT * FROM users WHERE name = 'admin\' OR 1=1 -- '`

	result, err := Compare(template, runtime, Config{Dialect: MySQL})
	if err != nil {
		t.Fatal(err)
	}
	if !result.Allowed {
		t.Fatalf("default MySQL treats escaped quote as data: %#v", result.Findings)
	}

	result, err = Compare(template, runtime, Config{Dialect: MySQL, NoBackslashEscapes: true})
	if err != nil {
		t.Fatal(err)
	}
	if result.Allowed || !hasFinding(result, CodeTemplateMismatch) {
		t.Fatalf("NO_BACKSLASH_ESCAPES injection accepted: %#v", result)
	}
}

func TestLegalMySQLParameterizedQuery(t *testing.T) {
	template := "SELECT `u`.`id`, u.name FROM `users` AS u " +
		"WHERE u.name = ? AND u.score >= ? AND u.created_at BETWEEN ? AND ? " +
		"ORDER BY u.id DESC LIMIT ?"
	runtime := "SELECT `u`.`id`, u.name FROM `users` AS u " +
		"WHERE u.name = 'O\\'Reilly' AND u.score >= -5.5 " +
		"AND u.created_at BETWEEN '2026-01-01' AND '2026-01-31' " +
		"ORDER BY u.id DESC LIMIT 25"
	result, err := Compare(template, runtime, Config{Dialect: MySQL})
	if err != nil {
		t.Fatal(err)
	}
	if !result.Allowed {
		t.Fatalf("legal MySQL query rejected: %#v", result.Findings)
	}
}

func TestLegalSQLiteParameterizedQuery(t *testing.T) {
	template := `SELECT [id], "name" FROM [users] WHERE tenant_id = ? AND name = ? ORDER BY id LIMIT ?`
	runtime := `SELECT [id], "name" FROM [users] WHERE tenant_id = 7 AND name = 'a''b' ORDER BY id LIMIT 10`
	result, err := Compare(template, runtime, Config{Dialect: SQLite})
	if err != nil {
		t.Fatal(err)
	}
	if !result.Allowed {
		t.Fatalf("legal SQLite query rejected: %#v", result.Findings)
	}
}

func TestRuntimeParseErrorsFailClosed(t *testing.T) {
	tests := []string{
		"SELECT * FROM users WHERE id = $1 /*",
		"SELECT * FROM users WHERE id = $1)",
		"SELECT 'unterminated",
	}
	for _, runtime := range tests {
		result, err := Compare("SELECT * FROM users WHERE id = $1", runtime, Config{Dialect: PostgreSQL})
		if err != nil {
			t.Fatal(err)
		}
		if result.Allowed {
			t.Fatalf("malformed runtime accepted: %q", runtime)
		}
	}
}

func TestGuardRegistrationAndLookup(t *testing.T) {
	guard, err := NewGuard(Config{Dialect: PostgreSQL})
	if err != nil {
		t.Fatal(err)
	}
	if err := guard.Register("user-by-id", "SELECT id, name FROM users WHERE id = $1"); err != nil {
		t.Fatal(err)
	}
	if err := guard.Register("user-by-id", "SELECT 1"); err == nil {
		t.Fatal("duplicate registration succeeded")
	}
	if err := guard.Register("multi", "SELECT 1; SELECT 2"); err == nil {
		t.Fatal("multi-statement template registration succeeded")
	}

	result := guard.Check("user-by-id", "SELECT id, name FROM users WHERE id = 42")
	if !result.Allowed {
		t.Fatalf("valid query rejected: %#v", result.Findings)
	}
	result = guard.Check("missing", "SELECT 1")
	if result.Allowed || !hasFinding(result, CodeUnknownTemplate) {
		t.Fatalf("missing template did not fail closed: %#v", result)
	}
}

func replaceValue(values map[string]string, key, value string) map[string]string {
	clone := make(map[string]string, len(values))
	for existingKey, existingValue := range values {
		clone[existingKey] = existingValue
	}
	clone[key] = value
	return clone
}

func hasFinding(result ValidationResult, code FindingCode) bool {
	for _, finding := range result.Findings {
		if finding.Code == code {
			return true
		}
	}
	return false
}
