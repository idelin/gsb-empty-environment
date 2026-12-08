package streamlex

// EventKind identifies the kind of an [Event] emitted by the lexer.
type EventKind uint8

const (
	// EvBlockOpen marks the opening of a block. Event.Text holds the block
	// type name; its labels are delivered as preceding EvBlockLabel events.
	EvBlockOpen EventKind = iota + 1
	// EvBlockClose marks the closing brace of a block.
	EvBlockClose
	// EvBlockLabel holds one bare or quoted block label.
	EvBlockLabel
	// EvKey holds an attribute key identifier.
	EvKey
	// EvLiteral holds a decoded string/heredoc segment or a bare word value.
	EvLiteral
	// EvStringOpen marks the opening quote of a double quoted string.
	EvStringOpen
	// EvStringClose marks the closing quote of a double quoted string.
	EvStringClose
	// EvHeredocOpen marks the <<MARK / <<-MARK opener line (without newline).
	EvHeredocOpen
	// EvHeredocClose marks the closing marker line.
	EvHeredocClose
	// EvInterpStart marks a ${ interpolation opener.
	EvInterpStart
	// EvInterpEnd marks the matching } of an interpolation.
	EvInterpEnd
	// EvDirectiveStart marks a %{ if / for / else / else if / ... } opener.
	EvDirectiveStart
	// EvDirectiveEnd marks %{ endif } or %{ endfor }; else/else-if openers
	// also carry a directive-end event for the preceding branch.
	EvDirectiveEnd
	// EvComment holds a complete line or block comment.
	EvComment
)

// EventKind.String renders the kind for diagnostics and tests.
func (k EventKind) String() string {
	switch k {
	case EvBlockOpen:
		return "BlockOpen"
	case EvBlockClose:
		return "BlockClose"
	case EvBlockLabel:
		return "BlockLabel"
	case EvKey:
		return "Key"
	case EvLiteral:
		return "Literal"
	case EvStringOpen:
		return "StringOpen"
	case EvStringClose:
		return "StringClose"
	case EvHeredocOpen:
		return "HeredocOpen"
	case EvHeredocClose:
		return "HeredocClose"
	case EvInterpStart:
		return "InterpStart"
	case EvInterpEnd:
		return "InterpEnd"
	case EvDirectiveStart:
		return "DirectiveStart"
	case EvDirectiveEnd:
		return "DirectiveEnd"
	case EvComment:
		return "Comment"
	default:
		return "Unknown"
	}
}

// Directive identifies the concrete directive of an EvDirectiveStart event.
type Directive uint8

const (
	DirNone   Directive = iota
	DirIf               // %{ if expr }
	DirFor              // %{ for ... }
	DirElse             // %{ else }
	DirElseIf           // %{ else if expr }
	DirEndIf            // %{ endif }
	DirEndFor           // %{ endfor }
)

func (d Directive) String() string {
	switch d {
	case DirIf:
		return "if"
	case DirFor:
		return "for"
	case DirElse:
		return "else"
	case DirElseIf:
		return "else if"
	case DirEndIf:
		return "endif"
	case DirEndFor:
		return "endfor"
	default:
		return ""
	}
}

// Pos is a 0-based byte offset together with a 1-based line and column.
// Column counts bytes from the start of the current line.
type Pos struct {
	Offset int
	Line   int
	Column int
}

// Event is a single lexical/structural dispatch.
//
// Text aliases the lexer's internal buffer and is only valid during the
// callback. Begin is inclusive, End is exclusive, both are byte offsets.
type Event struct {
	Kind      EventKind
	Directive Directive
	Flags     EventFlags
	Begin     Pos
	End       Pos
	Text      []byte
}

// EventFlags carry optional modifier bits.
type EventFlags uint8

const (
	// FlagTrimLeft means the opener carried a ~ marker that trims preceding
	// whitespace (${~ or %{~).
	FlagTrimLeft EventFlags = 1 << iota
	// FlagTrimRight means the closer carried a ~ marker (~} or ~).
	FlagTrimRight
	// FlagHeredocIndent marks a <<- indent-stripped heredoc opener.
	FlagHeredocIndent
)

// Error is a lexical/structural failure. Pos points at the exact byte where
// the violation begins (for an unclosed delimiter it is the opener position).
type Error struct {
	Msg string
	Pos Pos
}

func (e *Error) Error() string {
	return "streamlex: " + e.Msg
}

// Sink receives events while [Lexer.Write] progresses. It must not retain the
// Event.Text slice beyond the call.
type Sink func(Event)

// Buffer sizes. The total resident state of a Lexer is kept below 64 KiB; the
// compile-time assertion in lexer.go enforces this.
const (
	workBufSize   = 16 * 1024
	maxContexts   = 64
	maxBlocks     = 48
	maxDirectives = 48
	maxLabels     = 8
	nameBufSize   = 96
	labelBufSize  = 192
	markerBufSize = 96
)

// frameKind labels an entry of the recursive template/context stack.
type frameKind uint8

const (
	fString      frameKind = iota + 1 // double quoted string body
	fHeredoc                          // heredoc body
	fInterp                           // ${ ... } expression
	fDirect                           // %{ ... } expression (directive)
	fLabelString                      // quoted block label (writes into labelBuf)
)

// frame is one level of the recursive template stack.
type frame struct {
	kind        frameKind
	openPos     Pos // position of the opening delimiter
	resume      lexState
	trimLeft    bool
	trimRight   bool
	braceDepth  int  // object braces inside an expression frame
	stripIndent int  // heredoc: indent width of the opener line
	lineIndent  int  // heredoc: leading indentation seen on the current line
	atLineStart bool // heredoc: cursor is at the first byte of a line
	segOpen     bool // a literal segment has been started
	segStart    Pos  // begin position of the open literal segment
	marker      [markerBufSize]byte
	markerLen   int
}

// blockEntry tracks an open top-level block.
type blockEntry struct {
	name     [nameBufSize]byte
	nameLen  int
	openPos  Pos
	indent   int
	labelCnt int
}

// labelEntry records one block label's begin position and buffer range.
type labelEntry struct {
	begin  Pos
	start  int
	end    int
	quoted bool
}

// lexState is the machine state.
type lexState uint8
