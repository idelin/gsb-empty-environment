package sparql

// EventType is the kind of a streaming parser event.
type EventType string

const (
	// EventDocumentStart is emitted once before any source token.
	EventDocumentStart EventType = "document-start"
	// EventDocumentEnd is emitted after Close successfully reaches EOF.
	EventDocumentEnd EventType = "document-end"

	// EventBaseDecl is a completed BASE declaration. IRI contains the
	// resolved base URI.
	EventBaseDecl EventType = "base-declaration"
	// EventPrefixDecl is a completed PREFIX declaration. IRI is the bound
	// namespace and Prefix is the label without its colon.
	EventPrefixDecl EventType = "prefix-declaration"

	// EventIRI is a bare IRIREF. IRI is its decoded reference, resolved when
	// it is a BASE declaration or otherwise relative? Bare IRIs in patterns
	// are not automatically resolved against BASE? SPARQL IRIref may be
	// relative and base resolves it. We resolve all IRI references against
	// the active BASE for consistent expanded values.
	EventIRI EventType = "iri"
	// EventPrefixedName is a prefix:local name. IRI is the expanded value.
	EventPrefixedName EventType = "prefixed-name"
	// EventLiteral is a normalized RDF literal.
	EventLiteral EventType = "literal"
	// EventVariable is a ?var or $var. Text contains the variable name.
	EventVariable EventType = "variable"
	// EventNumber is a numeric lexical token.
	EventNumber EventType = "number"
	// EventWord is a non-keyword bare word.
	EventWord EventType = "word"
	// EventBlankNode is _:label or the blank node [] punctuation form.
	EventBlankNode EventType = "blank-node"
	// EventKeyword is a recognized SPARQL keyword. Keyword is canonical upper.
	EventKeyword EventType = "keyword"
	// EventPunctuation is an operator or delimiter token. Text is its source
	// spelling after codepoint-escape decoding.
	EventPunctuation EventType = "punctuation"
	// EventComment is a # comment. Text excludes the leading '#'.
	EventComment EventType = "comment"

	// EventStatementStart marks the first token of a query/update statement.
	EventStatementStart EventType = "statement-start"
	// EventStatementEnd marks the terminator of a top-level statement.
	EventStatementEnd EventType = "statement-end"
	// EventGroupStart marks an opening '{' and its inferred graph/group role.
	EventGroupStart EventType = "group-start"
	// EventGroupEnd marks the matching '}'.
	EventGroupEnd EventType = "group-end"
	// EventSubqueryStart marks a nested query form.
	EventSubqueryStart EventType = "subquery-start"
	// EventSubqueryEnd marks completion of a nested query's closing group.
	EventSubqueryEnd EventType = "subquery-end"
)

// BoundaryKind describes the grammatical role of a brace boundary.
type BoundaryKind string

const (
	BoundaryGroup    BoundaryKind = "group"
	BoundaryWhere    BoundaryKind = "where"
	BoundaryGraph    BoundaryKind = "graph"
	BoundaryInsert   BoundaryKind = "insert"
	BoundaryDelete   BoundaryKind = "delete"
	BoundaryData     BoundaryKind = "data"
	BoundarySubquery BoundaryKind = "subquery"
	BoundaryUpdate   BoundaryKind = "update"
	BoundaryUnknown  BoundaryKind = "unknown"
)

// StatementKind identifies a top-level or nested query/update statement.
type StatementKind string

const (
	StatementUnknown     StatementKind = ""
	StatementSelect      StatementKind = "SELECT"
	StatementConstruct   StatementKind = "CONSTRUCT"
	StatementAsk         StatementKind = "ASK"
	StatementDescribe    StatementKind = "DESCRIBE"
	StatementData        StatementKind = "DATA"
	StatementInsertData  StatementKind = "INSERT DATA"
	StatementDeleteData  StatementKind = "DELETE DATA"
	StatementDeleteWhere StatementKind = "DELETE WHERE"
	StatementInsert      StatementKind = "INSERT"
	StatementDelete      StatementKind = "DELETE"
	StatementWith        StatementKind = "WITH"
	StatementLoad        StatementKind = "LOAD"
	StatementClear       StatementKind = "CLEAR"
	StatementDrop        StatementKind = "DROP"
	StatementAdd         StatementKind = "ADD"
	StatementMove        StatementKind = "MOVE"
	StatementCopy        StatementKind = "COPY"
	StatementCreate      StatementKind = "CREATE"
)

// Event is one immutable streaming notification. All coordinate fields refer
// to the original byte stream, so chunk boundaries never alter them.
type Event struct {
	Type      EventType     `json:"type"`
	Span      Span          `json:"span"`
	Depth     int           `json:"depth"`
	Text      string        `json:"text,omitempty"`
	IRI       string        `json:"iri,omitempty"`
	Prefix    string        `json:"prefix,omitempty"`
	Local     string        `json:"local,omitempty"`
	Value     string        `json:"value,omitempty"`
	Language  string        `json:"language,omitempty"`
	DataType  string        `json:"dataType,omitempty"`
	Keyword   string        `json:"keyword,omitempty"`
	Boundary  BoundaryKind  `json:"boundary,omitempty"`
	Statement StatementKind `json:"statement,omitempty"`
}

// Handler receives parser events. Returning an error stops parsing and is
// wrapped as ErrHandler.
type Handler interface {
	HandleEvent(Event) error
}

// HandlerFunc adapts a function to Handler.
type HandlerFunc func(Event) error

// HandleEvent calls f.
func (f HandlerFunc) HandleEvent(event Event) error { return f(event) }

// CollectingHandler stores every event. It is primarily intended for tests
// and moderate inputs; production consumers should use a streaming Handler
// and avoid retaining the complete event log.
type CollectingHandler struct {
	Events []Event
}

// HandleEvent appends event to the collector.
func (h *CollectingHandler) HandleEvent(event Event) error {
	h.Events = append(h.Events, event)
	return nil
}

// Option configures a StreamParser.
type Option func(*config)

type config struct {
	handler Handler
}

// WithHandler sets the event handler. A handler is also accepted directly by
// NewStreamParser for convenient construction.
func WithHandler(handler Handler) Option {
	return func(c *config) { c.handler = handler }
}
