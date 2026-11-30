package sqlguard

import (
	"errors"
	"strings"
	"testing"
)

func TestPostgreSQLLexing(t *testing.T) {
	t.Run("dollar quoted string owns semicolons and comments", func(t *testing.T) {
		query := `SELECT $tag$'; DROP TABLE users; -- $tag$`
		tokens, err := Lex(query, PostgreSQL)
		if err != nil {
			t.Fatal(err)
		}
		if len(tokens) != 2 || tokens[1].Kind != TokenString {
			t.Fatalf("tokens = %#v", tokens)
		}
		if tokens[1].Value != `'; DROP TABLE users; -- ` {
			t.Fatalf("string value = %q", tokens[1].Value)
		}
		parsed, err := Parse(query, PostgreSQL)
		if err != nil {
			t.Fatal(err)
		}
		if len(parsed.Statements) != 1 {
			t.Fatalf("statements = %d", len(parsed.Statements))
		}
	})

	t.Run("empty dollar tag and placeholders", func(t *testing.T) {
		tokens, err := Lex(`SELECT $$a;b$$, $1, $22::int`, PostgreSQL)
		if err != nil {
			t.Fatal(err)
		}
		if tokens[1].Kind != TokenString || tokens[1].Value != "a;b" {
			t.Fatalf("dollar string token = %#v", tokens[1])
		}
		if tokens[3].Kind != TokenPlaceholder || tokens[3].Text != "$1" {
			t.Fatalf("$1 token = %#v", tokens[3])
		}
		if tokens[5].Kind != TokenPlaceholder || tokens[5].Text != "$22" {
			t.Fatalf("$22 token = %#v", tokens[5])
		}
	})

	t.Run("E string backslash escapes quote", func(t *testing.T) {
		tokens, err := Lex(`SELECT E'it\'s fine'`, PostgreSQL)
		if err != nil {
			t.Fatal(err)
		}
		if len(tokens) != 2 || tokens[1].Kind != TokenString {
			t.Fatalf("tokens = %#v", tokens)
		}
		if tokens[1].Value != "it's fine" || tokens[1].Prefix != "E" {
			t.Fatalf("string = %#v", tokens[1])
		}
	})

	t.Run("standard string does not treat backslash as an escape", func(t *testing.T) {
		_, err := Lex(`SELECT 'it\'s'`, PostgreSQL)
		if err == nil {
			t.Fatal("expected unterminated string error")
		}
		var lexErr *LexError
		if !errors.As(err, &lexErr) {
			t.Fatalf("error = %T %v", err, err)
		}
	})

	t.Run("nested block comments close at matching nesting level", func(t *testing.T) {
		query := `SELECT 1 /* outer /* inner */ still outer */, 2`
		tokens, err := Normalize(query, PostgreSQL)
		if err != nil {
			t.Fatal(err)
		}
		if got := compactValues(tokens); got != "SELECT,1,,,2" {
			t.Fatalf("normalized = %q", got)
		}
	})

	t.Run("unterminated nested comment is rejected", func(t *testing.T) {
		_, err := Lex(`SELECT 1 /* outer /* inner */`, PostgreSQL)
		if err == nil {
			t.Fatal("expected unterminated block comment")
		}
	})

	t.Run("unterminated dollar string is rejected", func(t *testing.T) {
		_, err := Lex(`SELECT $a$body$b$`, PostgreSQL)
		if err == nil {
			t.Fatal("expected unterminated dollar-quoted string")
		}
	})
}

func TestMySQLConditionalComments(t *testing.T) {
	query := `SELECT 1 /*!50000 UNION SELECT 2*/`

	t.Run("version at or below target is expanded", func(t *testing.T) {
		tokens, err := Normalize(query, MySQL, WithMySQLVersionParts(8, 0, 0))
		if err != nil {
			t.Fatal(err)
		}
		if got := compactValues(tokens); got != "SELECT,1,UNION,SELECT,2" {
			t.Fatalf("normalized = %q", got)
		}
		for _, token := range tokens[2:] {
			if !token.FromConditionalComment {
				t.Fatalf("token %#v is not marked as conditional", token)
			}
		}
	})

	t.Run("version above target remains comment", func(t *testing.T) {
		tokens, err := Normalize(query, MySQL, WithMySQLVersion(49999))
		if err != nil {
			t.Fatal(err)
		}
		if got := compactValues(tokens); got != "SELECT,1" {
			t.Fatalf("normalized = %q", got)
		}
	})

	t.Run("unversioned conditional comment is always expanded", func(t *testing.T) {
		tokens, err := Normalize(`SELECT /*! 1 + 2 */`, MySQL, WithMySQLVersion(1))
		if err != nil {
			t.Fatal(err)
		}
		if got := compactValues(tokens); got != "SELECT,1,+,2" {
			t.Fatalf("normalized = %q", got)
		}
	})
}

func TestMySQLBackslashModes(t *testing.T) {
	query := `SELECT * FROM users WHERE name = 'admin\' OR 1=1 -- '`

	t.Run("default mode keeps escaped quote in the string", func(t *testing.T) {
		tokens, err := Normalize(query, MySQL)
		if err != nil {
			t.Fatal(err)
		}
		if got := compactValues(tokens); got != "SELECT,*,FROM,users,WHERE,name,=,string" {
			t.Fatalf("normalized = %q", got)
		}
	})

	t.Run("NO_BACKSLASH_ESCAPES closes the string early", func(t *testing.T) {
		tokens, err := Normalize(query, MySQL, WithoutBackslashEscapes())
		if err != nil {
			t.Fatal(err)
		}
		if got := compactValues(tokens); got != "SELECT,*,FROM,users,WHERE,name,=,string,OR,1,=,1" {
			t.Fatalf("normalized = %q", got)
		}
	})
}

func TestMySQLCommentRules(t *testing.T) {
	t.Run("dash dash needs whitespace", func(t *testing.T) {
		tight, err := Normalize(`SELECT 1 --1`, MySQL)
		if err != nil {
			t.Fatal(err)
		}
		if !containsKind(tight, TokenOperator) {
			t.Fatalf("tight comment was incorrectly removed: %#v", tight)
		}
		spaced, err := Normalize(`SELECT 1 -- 1`, MySQL)
		if err != nil {
			t.Fatal(err)
		}
		if got := compactValues(spaced); got != "SELECT,1" {
			t.Fatalf("spaced normalized = %q", got)
		}
	})

	t.Run("hash comment", func(t *testing.T) {
		tokens, err := Normalize("SELECT 1 # trailing\n, 2", MySQL)
		if err != nil {
			t.Fatal(err)
		}
		if got := compactValues(tokens); got != "SELECT,1,,,2" {
			t.Fatalf("normalized = %q", got)
		}
	})

	t.Run("backtick identifier escapes by doubling", func(t *testing.T) {
		tokens, err := Lex("SELECT `a``b` FROM `t`", MySQL)
		if err != nil {
			t.Fatal(err)
		}
		if tokens[1].Kind != TokenIdentifier || tokens[1].Value != "a`b" || !tokens[1].Quoted {
			t.Fatalf("identifier = %#v", tokens[1])
		}
	})

	t.Run("dollar-prefixed unquoted identifier", func(t *testing.T) {
		tokens, err := Lex(`SELECT $tag FROM t`, MySQL)
		if err != nil {
			t.Fatal(err)
		}
		if tokens[1].Kind != TokenIdentifier || tokens[1].Value != "$tag" {
			t.Fatalf("identifier = %#v", tokens[1])
		}
	})

	t.Run("digit-leading unquoted identifier", func(t *testing.T) {
		tokens, err := Lex(`SELECT 123abc, 1e3 FROM t`, MySQL)
		if err != nil {
			t.Fatal(err)
		}
		if tokens[1].Kind != TokenIdentifier || tokens[1].Value != "123abc" {
			t.Fatalf("identifier = %#v", tokens[1])
		}
		if tokens[3].Kind != TokenNumber || tokens[3].Value != "1e3" {
			t.Fatalf("number = %#v", tokens[3])
		}
	})
}

func TestSQLiteLexing(t *testing.T) {
	query := "SELECT [a b], \"c\", `d`, ?, ?12, :name, @x, $y, $1 FROM [t]"
	tokens, err := Lex(query, SQLite)
	if err != nil {
		t.Fatal(err)
	}
	var placeholders []string
	for _, token := range tokens {
		if token.Kind == TokenPlaceholder {
			placeholders = append(placeholders, token.Text)
		}
	}
	if strings.Join(placeholders, ",") != "?,?12,:name,@x,$y,$1" {
		t.Fatalf("placeholders = %v", placeholders)
	}
	if tokens[1].Kind != TokenIdentifier || tokens[1].Value != "a b" || !tokens[1].Quoted {
		t.Fatalf("bracket identifier = %#v", tokens[1])
	}
	if tokens[3].Kind != TokenIdentifier || tokens[3].Value != "c" || !tokens[3].Quoted {
		t.Fatalf("double-quoted identifier = %#v", tokens[3])
	}

	blob, err := Lex(`SELECT x'00ff'`, SQLite)
	if err != nil {
		t.Fatal(err)
	}
	if blob[1].Kind != TokenString || blob[1].Prefix != "x" {
		t.Fatalf("blob token = %#v", blob[1])
	}
}

func TestLexerRejectsUnterminatedConstructs(t *testing.T) {
	tests := []struct {
		name    string
		query   string
		dialect Dialect
	}{
		{"string", `SELECT 'x`, PostgreSQL},
		{"identifier", `SELECT "x`, PostgreSQL},
		{"block comment", `SELECT 1 /* x`, SQLite},
		{"conditional comment", `SELECT 1 /*!50000 UNION`, MySQL},
		{"dollar quote", `SELECT $x$body`, PostgreSQL},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			if _, err := Lex(test.query, test.dialect); err == nil {
				t.Fatal("expected an error")
			}
		})
	}
}

func TestLexerRejectsInvalidUTF8(t *testing.T) {
	for _, dialect := range []Dialect{PostgreSQL, MySQL, SQLite} {
		if _, err := Lex("SELECT \xff", dialect); err == nil {
			t.Fatalf("%s accepted invalid UTF-8", dialect)
		}
	}
}

func compactValues(tokens []Token) string {
	parts := make([]string, 0, len(tokens))
	for _, token := range tokens {
		if token.Kind == TokenComment {
			continue
		}
		switch token.Kind {
		case TokenString:
			parts = append(parts, "string")
		default:
			parts = append(parts, token.Value)
		}
	}
	return strings.Join(parts, ",")
}

func containsKind(tokens []Token, kind TokenKind) bool {
	for _, token := range tokens {
		if token.Kind == kind {
			return true
		}
	}
	return false
}
