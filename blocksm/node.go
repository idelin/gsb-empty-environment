package blocksm

// Kind identifies the block type of a [Node].
type Kind int

const (
	KindDocument Kind = iota
	KindHeading
	KindParagraph
	KindFencedCode
	KindBlockQuote
	KindList
	KindListItem
	KindTable
	KindTableRow
	KindTableCell
	KindThematicBreak
)

// String returns a stable human readable name for the kind.
func (k Kind) String() string {
	switch k {
	case KindDocument:
		return "document"
	case KindHeading:
		return "heading"
	case KindParagraph:
		return "paragraph"
	case KindFencedCode:
		return "fenced_code"
	case KindBlockQuote:
		return "block_quote"
	case KindList:
		return "list"
	case KindListItem:
		return "list_item"
	case KindTable:
		return "table"
	case KindTableRow:
		return "table_row"
	case KindTableCell:
		return "table_cell"
	case KindThematicBreak:
		return "thematic_break"
	default:
		return "unknown"
	}
}

// Alignment describes a table column's alignment derived from the delimiter row.
type Alignment int

const (
	AlignNone Alignment = iota
	AlignLeft
	AlignCenter
	AlignRight
)

// Node is one block in the structural tree. Nodes delivered through commit
// events are permanent; nodes returned by [Parser.OpenTail] belong to the
// speculative tail and are marked by Open == true.
type Node struct {
	ID       int64
	Kind     Kind
	Open     bool
	Level    int         // heading level (1-6), or list nesting depth
	Ordered  bool        // lists only
	Start    int         // ordered lists only: starting number
	Marker   string      // lists only: bullet character or ordered delimiter
	Tight    bool        // lists only: false once a blank line separates items
	Lang     string      // fenced code only: info string
	Fence    byte        // fenced code only: '`' or '~'
	FenceLen int         // fenced code only: opening fence length
	Align    []Alignment // table only: per-column alignment
	Header   bool        // table row only
	Text     string      // leaf text assembled from content events
	Children []*Node
	Parent   *Node
}

// Event is an immutable fact about a committed block. The parser never revises
// an emitted event; the speculative tail is exposed separately through
// [Parser.OpenTail] and [BuildTree].
type Event interface {
	eventMarker()
	// ParentID is the id of the container node that owns the event, or 0 for
	// top level blocks.
	ParentID() int64
}

// EventBase carries the owning container id shared by every event.
type EventBase struct{ Parent int64 }

func (EventBase) eventMarker()      {}
func (e EventBase) ParentID() int64 { return e.Parent }

// OpenEvent marks the start of a container or leaf that may carry content or
// children. A matching [CloseEvent] with the same node id is always emitted
// once the block is finalized.
type OpenEvent struct {
	EventBase
	Node *Node
}

// CloseEvent marks permanent finalization of the node with the given id.
type CloseEvent struct {
	EventBase
	ID int64
}

// LeafEvent carries finalized text content of an open leaf block. The data is
// a single logical line without its trailing newline, except for partial
// flushes of an over-long physical line, which are concatenated in order.
type LeafEvent struct {
	EventBase
	ID   int64
	Data string
}

// OpenEvent.eventMarker etc. are promoted through the embedded EventBase.
