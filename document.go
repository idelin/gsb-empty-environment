package kdl

// Arg preserves an emitted positional value and its optional annotation.
type Arg = Argument

// Node is a materialized KDL node. Properties use KDL rightmost-wins
// semantics while PropertyOrder keeps the first occurrence order.
type Node struct {
	ID            uint64           `json:"id"`
	ParentID      uint64           `json:"parentId"`
	Depth         int              `json:"depth"`
	Name          string           `json:"name"`
	NameRaw       string           `json:"nameRaw"`
	Type          *TypeAnnotation  `json:"type,omitempty"`
	Position      Position         `json:"position"`
	End           Position         `json:"end"`
	Args          []Argument       `json:"args,omitempty"`
	Properties    map[string]Value `json:"properties,omitempty"`
	PropertyOrder []string         `json:"propertyOrder,omitempty"`
	Children      []*Node          `json:"children,omitempty"`
}

// Document is the materialized root document.
type Document struct {
	Nodes []*Node `json:"nodes"`
}

// Builder is a Handler that constructs a deduplicated node tree.
type Builder struct {
	Document Document
	stack    []*Node
	nodes    map[uint64]*Node
}

// NewBuilder creates an empty event-to-tree builder.
func NewBuilder() *Builder {
	return &Builder{nodes: map[uint64]*Node{}}
}

// Handler returns the parser event handler for this builder.
func (b *Builder) Handler() Handler {
	return b.Handle
}

// Handle implements Handler.
func (b *Builder) Handle(event Event) {
	switch event.Kind {
	case EventNodeStart:
		info := event.Node
		node := &Node{
			ID: info.ID, ParentID: info.ParentID, Depth: info.Depth,
			Name: info.Name, NameRaw: info.NameRaw, Type: info.Type,
			Position: info.Position, End: info.End,
			Properties: map[string]Value{},
		}
		b.nodes[node.ID] = node
		if len(b.stack) > 0 {
			parent := b.stack[len(b.stack)-1]
			parent.Children = append(parent.Children, node)
		} else {
			b.Document.Nodes = append(b.Document.Nodes, node)
		}
		b.stack = append(b.stack, node)
	case EventArgument:
		if len(b.stack) > 0 {
			b.stack[len(b.stack)-1].Args = append(b.stack[len(b.stack)-1].Args, event.Argument)
		}
	case EventProperty:
		if len(b.stack) > 0 {
			node := b.stack[len(b.stack)-1]
			property := event.Property
			if _, exists := node.Properties[property.Key]; !exists {
				node.PropertyOrder = append(node.PropertyOrder, property.Key)
			}
			node.Properties[property.Key] = property.Value
		}
	case EventNodeEnd:
		if len(b.stack) > 0 {
			b.stack = b.stack[:len(b.stack)-1]
		}
	}
}

// ParseDocument parses data and builds a deduplicated document tree.
func ParseDocument(data []byte) (*Document, error) {
	builder := NewBuilder()
	if err := Parse(data, builder.Handler()); err != nil {
		return nil, err
	}
	return &builder.Document, nil
}
