package adaptiveplan

// Operator identifies a predicate operator. Equality is the primary supported
// binding operation for histogram value estimation.
type Operator string

const (
	OpEqual        Operator = "="
	OpNotEqual     Operator = "<>"
	OpLess         Operator = "<"
	OpLessEqual    Operator = "<="
	OpGreater      Operator = ">"
	OpGreaterEqual Operator = ">="
	OpBetween      Operator = "BETWEEN"
)

// ParameterSpec maps one prepared-statement bound parameter to a table column.
type ParameterSpec struct {
	Name     string
	Table    string
	Column   string
	Operator Operator
}

// Statement is the stable identity and metadata for a prepared statement.
type Statement struct {
	// Key uniquely identifies the normalized prepared statement.
	Key string

	// Fingerprint may contain a normalized SQL fingerprint for observability.
	Fingerprint string

	// Tables referenced by the statement.
	Tables []string

	// Parameters describes the bound parameters and their histogram columns.
	Parameters []ParameterSpec

	// HasJoin requests hash-join routing in the default high-selectivity planner.
	HasJoin bool
}

// Bindings contains actual values for ParameterSpec.Name.
type Bindings map[string]any
