// Package sqlguard provides dialect-aware SQL lexical normalization and
// parameterized-template validation for database proxies and WAFs.
//
// The package deliberately does not depend on an external SQL parser. Its
// lexer and the supported subset of statement structure are implemented in
// this repository.
package sqlguard

import (
	"fmt"
	"strings"
)

// Dialect identifies the SQL dialect used to interpret a query.
type Dialect string

const (
	// DialectUnspecified asks the inspector to compare PostgreSQL and MySQL.
	DialectUnspecified Dialect = ""
	DialectAuto                = DialectUnspecified
	DialectPostgreSQL  Dialect = "postgresql"
	DialectMySQL       Dialect = "mysql"
	DialectSQLite      Dialect = "sqlite"
)

// Short aliases for callers that prefer compact dialect names.
const (
	PostgreSQL      = DialectPostgreSQL
	Postgres        = DialectPostgreSQL
	DialectPostgres = DialectPostgreSQL
	MySQL           = DialectMySQL
	SQLite          = DialectSQLite
	SQLite3         = DialectSQLite
	DialectSQLite3  = DialectSQLite
)

// DefaultMySQLVersion is MySQL 8.0.0 in MySQL's 5/6-digit version encoding.
// It is used when Config.MySQLVersion is zero.
const DefaultMySQLVersion uint32 = 80000

// ParseDialect parses common spellings of the supported dialect names.
func ParseDialect(value string) (Dialect, error) {
	switch strings.ToLower(strings.TrimSpace(value)) {
	case "":
		return DialectUnspecified, nil
	case "postgres", "postgresql", "pg":
		return DialectPostgreSQL, nil
	case "mysql", "mariadb":
		return DialectMySQL, nil
	case "sqlite", "sqlite3":
		return DialectSQLite, nil
	default:
		return DialectUnspecified, fmt.Errorf("sqlguard: unsupported SQL dialect %q", value)
	}
}

func (d Dialect) valid() bool {
	switch d {
	case DialectPostgreSQL, DialectMySQL, DialectSQLite:
		return true
	default:
		return false
	}
}

// Config controls dialect-specific lexical interpretation.
type Config struct {
	Dialect Dialect

	// MySQLVersion is encoded as Mmmpp, for example 80000 for MySQL 8.0.0
	// and 50731 for MySQL 5.7.31. Zero selects DefaultMySQLVersion.
	MySQLVersion uint32

	// NoBackslashEscapes enables MySQL's NO_BACKSLASH_ESCAPES sql_mode.
	NoBackslashEscapes bool
}

// MySQLVersionNumber encodes major, minor, and patch in MySQL's version-comment
// format. For example, (8, 0, 36) becomes 80036.
func MySQLVersionNumber(major, minor, patch uint32) uint32 {
	return major*10000 + minor*100 + patch
}

// Option mutates a Config.
type Option func(*Config)

// WithDialect selects the SQL dialect.
func WithDialect(dialect Dialect) Option {
	return func(config *Config) {
		config.Dialect = dialect
	}
}

// WithMySQLVersion selects the target MySQL version used for versioned
// conditional comments. Version zero restores DefaultMySQLVersion.
func WithMySQLVersion(version uint32) Option {
	return func(config *Config) {
		config.MySQLVersion = version
	}
}

// WithMySQLVersionParts is a convenience wrapper around WithMySQLVersion.
func WithMySQLVersionParts(major, minor, patch uint32) Option {
	return WithMySQLVersion(MySQLVersionNumber(major, minor, patch))
}

// WithNoBackslashEscapes controls MySQL NO_BACKSLASH_ESCAPES interpretation.
func WithNoBackslashEscapes(enabled bool) Option {
	return func(config *Config) {
		config.NoBackslashEscapes = enabled
	}
}

// WithoutBackslashEscapes is shorthand for WithNoBackslashEscapes(true).
func WithoutBackslashEscapes() Option {
	return WithNoBackslashEscapes(true)
}

func resolveConfig(dialect Dialect, opts []Option) (Config, error) {
	return resolveConfigValue(Config{Dialect: dialect}, opts)
}

func resolveConfigValue(config Config, opts []Option) (Config, error) {
	for _, option := range opts {
		if option != nil {
			option(&config)
		}
	}
	if !config.Dialect.valid() {
		return Config{}, fmt.Errorf("sqlguard: a concrete dialect is required")
	}
	if config.Dialect == DialectMySQL && config.MySQLVersion == 0 {
		config.MySQLVersion = DefaultMySQLVersion
	}
	return config, nil
}
