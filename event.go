package kdl

// EventKind identifies the semantic event emitted by a Parser.
type EventKind uint8

const (
	// EventNodeStart is emitted after a node name and its optional node type
	// annotation have been parsed.
	EventNodeStart EventKind = iota + 1
	// EventType is emitted when a type annotation closing parenthesis is read.
	EventType
	// EventArgument is emitted for a complete positional value.
	EventArgument
	// EventProperty is emitted for every complete key/value property.
	// Property.Replaces is true for repeated keys; applying the events as
	// upserts gives the KDL rightmost-wins deduplicated property map.
	EventProperty
	// EventNodeEnd is emitted when a node reaches its terminator, closing
	// child block, or end of stream.
	EventNodeEnd
)

func (k EventKind) String() string {
	switch k {
	case EventNodeStart:
		return "node-start"
	case EventType:
		return "type"
	case EventArgument:
		return "argument"
	case EventProperty:
		return "property"
	case EventNodeEnd:
		return "node-end"
	default:
		return "unknown"
	}
}

// TargetKind says whether a type annotation belongs to a node name or value.
type TargetKind uint8

const (
	TargetNode TargetKind = iota + 1
	TargetValue
)

// ValueKind is the coarse KDL 2.0 value category.
type ValueKind uint8

const (
	ValueString ValueKind = iota + 1
	ValueNumber
	ValueBool
	ValueNull
)

func (k ValueKind) String() string {
	switch k {
	case ValueString:
		return "string"
	case ValueNumber:
		return "number"
	case ValueBool:
		return "bool"
	case ValueNull:
		return "null"
	default:
		return "unknown"
	}
}

// Value is a decoded KDL value. Text is the decoded string for ValueString;
// for other kinds it is the lexical source spelling. Raw always contains the
// original token bytes excluding a type annotation.
type Value struct {
	Kind     ValueKind `json:"kind"`
	Text     string    `json:"text"`
	Raw      string    `json:"raw"`
	Bare     bool      `json:"bare,omitempty"`
	Bool     bool      `json:"bool,omitempty"`
	Position Position  `json:"position"`
	End      Position  `json:"end"`
}

// String returns the decoded textual value for strings and the source spelling
// for numbers and keywords.
func (v Value) String() string {
	if v.Kind == ValueString {
		return v.Text
	}
	if v.Raw != "" {
		return v.Raw
	}
	return v.Text
}

// TypeAnnotation is the content and location of a (type) annotation.
type TypeAnnotation struct {
	Name     string     `json:"name"`
	Raw      string     `json:"raw"`
	Target   TargetKind `json:"target"`
	Position Position   `json:"position"`
	End      Position   `json:"end"`
}

// Argument is a positional node entry. Index is zero-based among emitted
// arguments for the node; slashdash-discarded entries do not consume an index.
type Argument struct {
	Index int             `json:"index"`
	Value Value           `json:"value"`
	Type  *TypeAnnotation `json:"type,omitempty"`
}

// Property is one key/value entry. Occurrence is the one-based occurrence of
// Key on its node and Replaces marks a duplicate-key upsert.
type Property struct {
	Key        string          `json:"key"`
	KeyRaw     string          `json:"keyRaw"`
	Value      Value           `json:"value"`
	Type       *TypeAnnotation `json:"type,omitempty"`
	Occurrence int             `json:"occurrence"`
	Replaces   bool            `json:"replaces"`
}

// NodeInfo identifies a node at EventNodeStart.
type NodeInfo struct {
	ID       uint64          `json:"id"`
	ParentID uint64          `json:"parentId"`
	Depth    int             `json:"depth"`
	Name     string          `json:"name"`
	NameRaw  string          `json:"nameRaw"`
	Type     *TypeAnnotation `json:"type,omitempty"`
	Position Position        `json:"position"`
	End      Position        `json:"end"`
}

// NodeEndInfo identifies a closed node and its final rightmost-wins properties.
type NodeEndInfo struct {
	ID            uint64     `json:"id"`
	Depth         int        `json:"depth"`
	Name          string     `json:"name"`
	Position      Position   `json:"position"`
	End           Position   `json:"end"`
	Properties    []Property `json:"properties,omitempty"`
	PropertyOrder []string   `json:"propertyOrder,omitempty"`
}

// Event is one incremental parser notification.
type Event struct {
	Kind     EventKind       `json:"kind"`
	Position Position        `json:"position"`
	End      Position        `json:"end"`
	Depth    int             `json:"depth"`
	NodeID   uint64          `json:"nodeId"`
	ParentID uint64          `json:"parentId"`
	Type     *TypeAnnotation `json:"type,omitempty"`
	Node     NodeInfo        `json:"node,omitempty"`
	Argument Argument        `json:"argument,omitempty"`
	Property Property        `json:"property,omitempty"`
	NodeEnd  NodeEndInfo     `json:"nodeEnd,omitempty"`
}

// Handler receives parser events. Handlers must not retain Event values after
// the callback returns unless they copy the referenced fields.
type Handler func(Event)

// EventCollector is a simple Handler that retains all events.
type EventCollector struct {
	Events []Event
}

// Handle implements Handler.
func (c *EventCollector) Handle(event Event) {
	c.Events = append(c.Events, event)
}

// Collect parses data in one chunk and returns all semantic events.
func Collect(data []byte) ([]Event, error) {
	collector := &EventCollector{}
	parser := NewParser(collector.Handle)
	if err := parser.Feed(data); err != nil {
		return collector.Events, err
	}
	if err := parser.Close(); err != nil {
		return collector.Events, err
	}
	return collector.Events, nil
}
