package blocksm

import "io"

// DefaultFlushLimit is the maximum number of bytes retained for a single
// speculative physical line or buffered paragraph before its immutable prefix
// is flushed at a UTF-8 rune boundary.
const DefaultFlushLimit = 32 * 1024

// Option configures a [Parser].
type Option func(*Parser)

// WithEventHandler installs the sink for the committed event stream. A nil
// handler makes the parser discard events (useful for memory benchmarking).
func WithEventHandler(h func(Event)) Option {
	return func(p *Parser) { p.handler = h }
}

// WithFlushLimit overrides [DefaultFlushLimit]. The value must be positive;
// smaller values trade a little extra event granularity for lower peak memory.
func WithFlushLimit(n int) Option {
	return func(p *Parser) {
		if n > 0 {
			p.flushLimit = n
		}
	}
}

// frame is one active container on the live stack: either a block quote or a
// list item (the owning list node is cached on the item frame).
type frame struct {
	node      *Node
	list      *Node
	blankSeen bool
	markerCol int
}

// Parser is the incremental block-level state machine. It is safe for a single
// goroutine at a time, which matches the typical streaming RPC handler model.
type Parser struct {
	handler    func(Event)
	flushLimit int
	nextID     int64

	// buf holds only the unconsumed suffix of the input: at most one partial
	// physical line, plus a possible dangling CR awaiting its partner LF.
	buf []byte

	// pendingLF is true when the previous line ended with a CR whose possible
	// LF partner has not been observed yet. A leading LF in the next write is
	// then the partner and must not create a spurious blank line.
	pendingLF bool

	// frames is the live container stack (block quotes and list items).
	frames []*frame

	// leaf is the current speculative/open leaf block, or nil between blocks.
	leaf *leafState

	// retainedBytes tracks parser-owned content bytes (excluding event payloads
	// handed to the handler, which the parser does not retain).
	retainedBytes int
}

// NewParser creates a state machine with the given optional configuration.
func NewParser(opts ...Option) *Parser {
	p := &Parser{
		handler:    func(Event) {},
		flushLimit: DefaultFlushLimit,
	}
	for _, opt := range opts {
		opt(p)
	}
	if p.handler == nil {
		p.handler = func(Event) {}
	}
	return p
}

var _ io.Writer = (*Parser)(nil)

// Write appends bytes to the machine and advances the state as far as possible.
// It never returns an error and always consumes the full slice. Splitting one
// document across any number of Write calls yields identical results.
func (p *Parser) Write(data []byte) (int, error) {
	if len(data) == 0 {
		return 0, nil
	}
	p.buf = append(p.buf, data...)
	p.extractLines(false)
	return len(data), nil
}

// WriteString is a convenience wrapper around [Parser.Write].
func (p *Parser) WriteString(s string) (int, error) {
	return p.Write([]byte(s))
}

// Close flushes the trailing partial line (if any) and seals every still open
// block. It is idempotent in the sense that further writes start a fresh
// document only after [Parser.Reset]; calling Close twice is harmless.
func (p *Parser) Close() error {
	p.extractLines(true)
	if p.leaf != nil {
		p.sealLeaf()
	}
	for len(p.frames) > 0 {
		p.popFrame()
	}
	p.buf = nil
	p.retainedBytes = 0
	return nil
}

// Reset returns the machine to its initial state while keeping the configured
// handler and flush limit.
func (p *Parser) Reset() {
	h := p.handler
	lim := p.flushLimit
	*p = Parser{handler: h, flushLimit: lim}
}

// MemoryBytes reports an upper-bound estimate of the machine's resident memory
// in bytes: the unconsumed buffer, the live container stack and every retained
// speculative-tail buffer. Committed payloads are excluded because they are
// handed to the event handler and not retained.
func (p *Parser) MemoryBytes() int {
	n := cap(p.buf) + len(p.frames)*128
	if p.leaf != nil {
		n += p.leaf.retained()
	}
	return n
}

func (p *Parser) newID() int64 {
	p.nextID++
	return p.nextID
}

func (p *Parser) parentID() int64 {
	if len(p.frames) == 0 {
		return 0
	}
	return p.frames[len(p.frames)-1].node.ID
}

// extractLines drains every complete physical line from buf. When atEOF is
// true a dangling final CR or a final partial line is also processed.
func (p *Parser) extractLines(atEOF bool) {
	for len(p.buf) > 0 {
		idx, term := nextLineEnd(p.buf)
		switch {
		case idx >= 0:
			line := p.buf[:idx]
			consume := idx + 1
			if term == '\r' && idx+1 < len(p.buf) && p.buf[idx+1] == '\n' {
				consume = idx + 2 // CRLF seen together
				p.pendingLF = false
			} else if term == '\r' {
				// Bare CR, or the first half of a CRLF pair in the next write.
				p.pendingLF = true
			} else if term == '\n' && idx == 0 && p.pendingLF {
				// Dangling partner of the previous CR: not a real blank line.
				p.pendingLF = false
				p.buf = p.buf[1:]
				continue
			} else if term == '\n' {
				p.pendingLF = false
			}
			p.processLine(line)
			p.buf = p.buf[consume:]
			p.compactBuf()
		case len(p.buf) > p.flushLimit:
			// Over-long physical line with no terminator yet: stream an
			// immutable prefix cut at a UTF-8 rune boundary.
			cut := runeBoundaryCut(p.buf, p.flushLimit)
			p.flushPartial(p.buf[:cut])
			p.buf = p.buf[cut:]
			p.compactBuf()
		default:
			return
		}
	}
}

// compactBuf reclaims over-allocated backing storage once the live suffix is
// small relative to the capacity, keeping resident memory near the flush limit
// instead of letting repeated append doubling accumulate.
func (p *Parser) compactBuf() {
	if cap(p.buf) <= p.flushLimit*2 {
		return
	}
	if len(p.buf)*2 >= cap(p.buf) {
		return
	}
	live := make([]byte, len(p.buf), p.flushLimit*2)
	copy(live, p.buf)
	p.buf = live
}

// flushPartial streams an immutable prefix of an over-long physical line that
// has no terminator yet. The cut position is chosen at a rune boundary and
// depends only on byte count, never on how Write calls were split.
func (p *Parser) flushPartial(prefix []byte) {
	if p.leaf != nil && p.leaf.kind == leafCode {
		p.emitCodeLine(prefix)
		return
	}
	if p.leaf != nil && p.leaf.kind == leafParagraph {
		p.lockParagraph()
		p.emit(LeafEvent{ID: p.leaf.node.ID, Data: string(prefix)})
		return
	}
	if p.leaf != nil && p.leaf.kind == leafTable {
		// An over-long physical row cannot be retained inside the table within
		// the memory budget. Finalize the table and stream the bytes through a
		// locked paragraph instead, preserving bounded resident memory.
		p.sealLeaf()
		p.openParagraph(prefix)
		p.lockParagraph()
		return
	}
	// No leaf yet: treat the bytes as the start of a paragraph. A structural
	// line can never exceed the flush limit before being recognized.
	p.openParagraph(prefix)
	p.lockParagraph()
}

// nextLineEnd returns the index of the first line terminator and its byte.
// It returns (-1, 0) when no terminator is present.
func nextLineEnd(b []byte) (int, byte) {
	for i, c := range b {
		if c == '\n' || c == '\r' {
			return i, c
		}
	}
	return -1, 0
}

// runeBoundaryCut returns the largest length <= limit that does not split a
// multi-byte UTF-8 sequence. ASCII-only content always cuts exactly at limit.
func runeBoundaryCut(b []byte, limit int) int {
	if limit >= len(b) {
		return len(b)
	}
	cut := limit
	for cut > 0 && isUTF8Cont(b[cut]) {
		cut--
	}
	if cut > 0 && isUTF8Lead(b[cut-1]) {
		// The lead byte at cut-1 begins a sequence whose continuations were
		// trimmed; move the cut before the lead byte.
		cut--
		for cut > 0 && isUTF8Cont(b[cut-1]) {
			cut--
		}
	}
	if cut == 0 {
		cut = limit // pathological: limit inside one huge rune; keep advancing
	}
	return cut
}

func isUTF8Cont(c byte) bool { return c&0xC0 == 0x80 }

func isUTF8Lead(c byte) bool { return c&0xC0 == 0xC0 }
