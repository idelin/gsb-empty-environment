package sqlguard

import "fmt"

// Divergence describes the first few semantic token differences found while
// interpreting one query as PostgreSQL and as MySQL.
type Divergence struct {
	Index      int    `json:"index"`
	Offset     int    `json:"offset,omitempty"`
	PostgreSQL string `json:"postgresql"`
	MySQL      string `json:"mysql"`
	Reason     string `json:"reason"`
}

// AmbiguityResult reports whether an undeclared query has different executable
// lexical semantics in PostgreSQL and MySQL.
type AmbiguityResult struct {
	Ambiguous       bool         `json:"ambiguous"`
	PostgreSQLError string       `json:"postgresql_error,omitempty"`
	MySQLError      string       `json:"mysql_error,omitempty"`
	Divergences     []Divergence `json:"divergences,omitempty"`
}

// DetectDialectAmbiguity compares the query under PostgreSQL and MySQL lexical
// and statement-boundary rules. MySQL version comments and backslash mode can
// be selected with options.
func DetectDialectAmbiguity(query string, opts ...Option) (AmbiguityResult, error) {
	base, err := resolveConfig(DialectMySQL, opts)
	if err != nil {
		return AmbiguityResult{}, err
	}
	pgConfig := Config{Dialect: DialectPostgreSQL}
	myVersion := base.MySQLVersion
	if myVersion == 0 {
		myVersion = DefaultMySQLVersion
	}
	myConfig := Config{
		Dialect:            DialectMySQL,
		MySQLVersion:       myVersion,
		NoBackslashEscapes: base.NoBackslashEscapes,
	}

	pgTokens, pgErr := normalize(query, pgConfig)
	myTokens, myErr := normalize(query, myConfig)
	result := AmbiguityResult{}
	if pgErr != nil {
		result.PostgreSQLError = pgErr.Error()
	}
	if myErr != nil {
		result.MySQLError = myErr.Error()
	}
	if (pgErr == nil) != (myErr == nil) {
		result.Ambiguous = true
		result.Divergences = append(result.Divergences, Divergence{
			Reason: "query is parseable in only one dialect",
		})
		return result, nil
	}
	if pgErr != nil && myErr != nil {
		return result, nil
	}

	limit := len(pgTokens)
	if len(myTokens) > limit {
		limit = len(myTokens)
	}
	for index := 0; index < limit; index++ {
		var pgToken, myToken Token
		pgExists := index < len(pgTokens)
		myExists := index < len(myTokens)
		if pgExists {
			pgToken = pgTokens[index]
		}
		if myExists {
			myToken = myTokens[index]
		}

		equal := pgExists && myExists && pgToken.sameStructure(myToken)
		if equal {
			continue
		}
		divergence := Divergence{
			Index:      index,
			PostgreSQL: tokenDescription(pgToken, pgExists),
			MySQL:      tokenDescription(myToken, myExists),
			Reason:     "dialect-normalized token semantics differ",
		}
		if pgExists {
			divergence.Offset = pgToken.Start
		} else if myExists {
			divergence.Offset = myToken.Start
		}
		result.Divergences = append(result.Divergences, divergence)
		result.Ambiguous = true
		if len(result.Divergences) == 8 {
			break
		}
	}
	return result, nil
}

// CrossDialectAmbiguity is an alias for DetectDialectAmbiguity.
func CrossDialectAmbiguity(query string, opts ...Option) (AmbiguityResult, error) {
	return DetectDialectAmbiguity(query, opts...)
}

func tokenDescription(token Token, exists bool) string {
	if !exists {
		return "<end>"
	}
	return fmt.Sprintf("%s %q", token.Kind, token.Value)
}
