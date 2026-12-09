package pgstream

import (
	"encoding/binary"
	"errors"
)

type phase uint8

const (
	phaseDetect phase = iota
	phaseInitial
	phaseStandard
)

type options struct {
	direction Direction
}

// Option configures a Parser.
type Option func(*options)

// WithDirection tells the parser which unidirectional byte stream is being
// parsed. DirectionAuto is appropriate for a stream that begins with a
// typeless client packet or for a shape-classified transcript.
func WithDirection(direction Direction) Option {
	return func(o *options) { o.direction = direction }
}

// slidingBuffer retains one reusable backing array. consumed is the number of
// bytes already parsed in the current Feed batch; compact moves the small
// unconsumed tail to the front so append can reuse the array.
type slidingBuffer struct {
	data     []byte
	consumed int
}

func (b *slidingBuffer) append(chunk []byte) {
	b.compact()
	b.data = append(b.data, chunk...)
}

func (b *slidingBuffer) pending() []byte {
	if b.consumed >= len(b.data) {
		return nil
	}
	return b.data[b.consumed:]
}

func (b *slidingBuffer) consume(n int) { b.consumed += n }

func (b *slidingBuffer) compact() {
	if b.consumed == 0 {
		return
	}
	if b.consumed >= len(b.data) {
		b.data = b.data[:0]
		b.consumed = 0
		return
	}
	copy(b.data, b.data[b.consumed:])
	b.data = b.data[:len(b.data)-b.consumed]
	b.consumed = 0
}

// Parser is an incremental PostgreSQL v3 stream parser.
//
// Feed may receive arbitrarily sized fragments, including one byte at a time.
// Parsing is stateful and deterministic: the logical event sequence is identical
// to parsing the complete byte slice in one call. Parser is not safe for
// concurrent use by multiple goroutines; create one Parser per stream.
//
// Event byte slices and Row.Columns storage are valid only during the
// EventHandler call. Use CloneEvent or Collector when events must be retained.
type Parser struct {
	handler EventHandler
	options options

	buffer     slidingBuffer
	offset     int64 // absolute offset of the first pending byte
	fed        int64 // total bytes accepted by Feed
	phase      phase
	detected   Direction
	copyFSM    CopyFSM
	rowColumns []Column
	fatal      *ParseError
	stopped    error
}

// NewParser creates a streaming parser. The handler is called synchronously for
// each complete initial packet, standard message, or DataRow.
func NewParser(handler EventHandler, opts ...Option) *Parser {
	p := &Parser{
		handler: handler,
		phase:   phaseDetect,
	}
	for _, opt := range opts {
		opt(&p.options)
	}
	return p
}

// Direction returns the effective direction used for ambiguous message types.
func (p *Parser) Direction() Direction { return p.effectiveDirection() }

// CopyState returns the current copy FSM state.
func (p *Parser) CopyState() CopyState { return p.copyFSM.State }

// CopyMode returns the current copy mode.
func (p *Parser) CopyMode() CopyMode { return p.copyFSM.Mode }

// BytesFed returns the total number of bytes accepted so far.
func (p *Parser) BytesFed() int64 { return p.fed }

// Offset returns the absolute offset of the first unconsumed buffered byte.
func (p *Parser) Offset() int64 { return p.offset }

// Err returns the first parse or handler error, if parsing aborted.
func (p *Parser) Err() error {
	if p.fatal != nil {
		return p.fatal
	}
	return p.stopped
}

// BeginCopy explicitly enters copy state for a coordinated directional stream.
func (p *Parser) BeginCopy(mode CopyMode) error {
	return p.copyFSM.begin(mode, p.fed)
}

// Reset returns the parser to its initial state while retaining its handler
// and configuration. Large retained buffers are released.
func (p *Parser) Reset() {
	if cap(p.buffer.data) > 64<<10 {
		p.buffer.data = nil
	} else {
		p.buffer.data = p.buffer.data[:0]
	}
	p.buffer.consumed = 0
	p.offset = 0
	p.fed = 0
	p.phase = phaseDetect
	p.detected = DirectionAuto
	p.copyFSM = CopyFSM{}
	p.rowColumns = nil
	p.fatal = nil
	p.stopped = nil
}

// Feed accepts the next arbitrary fragment of a PostgreSQL byte stream.
// It returns a *ParseError at the first protocol violation and leaves the
// parser aborted; later Feed calls return the same error.
func (p *Parser) Feed(data []byte) error {
	if p.fatal != nil {
		return p.fatal
	}
	if p.stopped != nil {
		return p.stopped
	}
	if len(data) != 0 {
		p.buffer.append(data)
		p.fed += int64(len(data))
	}

	for {
		needMore, err := p.parseOne()
		if err != nil {
			var parseErr *ParseError
			if errors.As(err, &parseErr) {
				p.fatal = parseErr
			} else {
				p.stopped = err
			}
			return err
		}
		if needMore {
			p.buffer.compact()
			return nil
		}
	}
}

// Write adapts Parser to io.Writer.
func (p *Parser) Write(data []byte) (int, error) {
	if err := p.Feed(data); err != nil {
		return len(data), err
	}
	return len(data), nil
}

// Finish marks the end of the byte stream and verifies that no framed payload
// or active copy protocol remains incomplete.
func (p *Parser) Finish() error {
	if p.fatal != nil {
		return p.fatal
	}
	if p.stopped != nil {
		return p.stopped
	}
	if pending := p.buffer.pending(); len(pending) != 0 {
		err := protocolError(CodeTruncated, ErrTruncated, p.fed,
			"stream ended with %d unparsed byte(s)", len(pending))
		p.fatal = err
		return err
	}
	if err := p.copyFSM.finish(p.fed); err != nil {
		var parseErr *ParseError
		if errors.As(err, &parseErr) {
			p.fatal = parseErr
		}
		return err
	}
	return nil
}

func (p *Parser) effectiveDirection() Direction {
	if p.options.direction != DirectionAuto {
		return p.options.direction
	}
	return p.detected
}

func (p *Parser) parseOne() (bool, error) {
	pending := p.buffer.pending()
	if len(pending) == 0 {
		return true, nil
	}

	if p.phase == phaseDetect {
		if len(pending) < 4 {
			return true, nil
		}
		first := pending[0]
		switch {
		case first == 0:
			// Typeless startup/negotiation/cancel length prefixes begin with
			// a zero high byte in all practical packets.
			p.phase = phaseInitial
		case isKnownMessageType(first):
			p.phase = phaseStandard
		case len(pending) >= 8 && isInitialRequestCode(binary.BigEndian.Uint32(pending[4:8])):
			p.phase = phaseInitial
		case len(pending) >= 5:
			// Unknown typed frame: remain standard so the dispatcher can
			// preserve it as UnknownMessage instead of misreading a length.
			p.phase = phaseStandard
		default:
			return true, nil
		}
	}

	if p.phase == phaseInitial {
		if len(pending) < 4 {
			return true, nil
		}
		length := binary.BigEndian.Uint32(pending[0:4])
		if length < 8 {
			return false, protocolError(CodeInvalidLength, ErrInvalidLength, p.offset,
				"initial packet length %d is smaller than the 8-byte code/version field", length)
		}
		if uint64(len(pending)) < uint64(length) {
			return true, nil
		}
		event, err := p.decodeInitial(pending[:length])
		if err != nil {
			return false, err
		}
		if p.options.direction == DirectionAuto {
			p.detected = DirectionClient
		}
		if err := p.dispatch(event); err != nil {
			return false, err
		}
		p.buffer.consume(int(length))
		p.offset += int64(length)
		p.phase = phaseStandard
		return false, nil
	}

	if len(pending) < 5 {
		return true, nil
	}
	messageType := pending[0]
	lengthOffset := p.offset + 1
	length := binary.BigEndian.Uint32(pending[1:5])
	if length < 4 {
		return false, protocolError(CodeInvalidLength, ErrInvalidLength, lengthOffset,
			"message length %d does not include the four-byte length field", length)
	}
	frameSize := uint64(1) + uint64(length)
	if uint64(len(pending)) < frameSize {
		return true, nil
	}
	typeOffset := p.offset
	frameEnd := int(frameSize)
	payload := pending[5:frameEnd]
	header := Header{
		Type:          messageType,
		Offset:        typeOffset,
		LengthOffset:  lengthOffset,
		PayloadOffset: typeOffset + 5,
		Length:        length,
	}
	event, err := p.decodeStandard(header, payload)
	if err != nil {
		return false, err
	}
	if err := p.dispatch(event); err != nil {
		return false, err
	}
	p.buffer.consume(frameEnd)
	p.offset += int64(frameSize)
	return false, nil
}

func (p *Parser) dispatch(event Event) error {
	if p.handler == nil {
		return nil
	}
	return p.handler(event)
}

func isInitialRequestCode(code uint32) bool {
	switch code {
	case ProtocolVersion30, SSLRequestCode, CancelRequestCode, GSSENCRequestCode:
		return true
	default:
		return false
	}
}

func isKnownMessageType(t byte) bool {
	switch t {
	// D/E/S/H each identify two direction-specific messages, so list the
	// byte once.
	case 'P', 'B', 'D', 'E', 'S', 'H', 'X', 'Q', 'F', 'p', 'T', 'C', 'Z',
		'N', 'K', 'R', 'A', 'G', 'W', 'd', 'c', 'f', '1', '2', '3', 't',
		'n', 'I', 's', 'V', 'v':
		return true
	default:
		return false
	}
}
