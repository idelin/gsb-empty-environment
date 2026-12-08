package openmetrics

import (
	"io"
)

// Config controls a streaming Parser.
type Config struct {
	MaxLineBytes int
	OnSample     func(Sample)
	OnMetadata   func(Metadata)
	OnLineError  func(LineError)
}

// Option configures a Parser.
type Option func(*Config)

// WithMaxLineBytes sets the maximum accepted logical line length. A non-positive
// value falls back to DefaultMaxLineBytes.
func WithMaxLineBytes(maxLineBytes int) Option {
	return func(config *Config) {
		if maxLineBytes > 0 {
			config.MaxLineBytes = maxLineBytes
		}
	}
}

// WithSampleHandler installs a callback invoked as soon as a sample line is
// complete. The Parser itself never retains emitted samples.
func WithSampleHandler(handler func(Sample)) Option {
	return func(config *Config) { config.OnSample = handler }
}

// WithMetadataHandler installs a callback for TYPE, HELP, UNIT, and EOF lines.
func WithMetadataHandler(handler func(Metadata)) Option {
	return func(config *Config) { config.OnMetadata = handler }
}

// WithLineErrorHandler installs a callback for each rejected physical line.
func WithLineErrorHandler(handler func(LineError)) Option {
	return func(config *Config) { config.OnLineError = handler }
}

// Parser is an incremental OpenMetrics text state machine.
//
// A Parser is not safe for concurrent use. Its retained memory is bounded by
// the configured line limit plus one active metric-family declaration; emitted
// events are returned from Feed/Finish or delivered to configured handlers.
type Parser struct {
	config Config

	offset     int64
	lineNumber int64
	lineStart  int64
	line       []byte
	lineBytes  int
	tooLong    bool

	familyName string
	familyType string
	hasFamily  bool
	eofSeen    bool
}

// NewParser creates a streaming parser with DefaultMaxLineBytes unless options
// override it.
func NewParser(options ...Option) *Parser {
	config := Config{MaxLineBytes: DefaultMaxLineBytes}
	for _, option := range options {
		option(&config)
	}
	if config.MaxLineBytes <= 0 {
		config.MaxLineBytes = DefaultMaxLineBytes
	}
	return &Parser{
		config:     config,
		lineNumber: 1,
	}
}

// Feed consumes the next arbitrary byte slice and returns all complete lines
// produced by this chunk. Chunk boundaries may occur anywhere, including
// inside escapes, numbers, comments, or CRLF.
func (p *Parser) Feed(data []byte) Result {
	var result Result
	p.feed(data, &result)
	return result
}

func (p *Parser) feed(data []byte, result *Result) {
	if p.config.MaxLineBytes <= 0 {
		p.config.MaxLineBytes = DefaultMaxLineBytes
	}
	if p.lineNumber == 0 {
		p.lineNumber = 1
	}
	for index := 0; index < len(data); index++ {
		b := data[index]
		p.offset++

		if b == '\n' {
			p.finishLine(p.offset, result)
			continue
		}

		if p.tooLong {
			continue
		}
		if p.lineBytes >= p.config.MaxLineBytes {
			p.tooLong = true
			p.line = p.line[:0]
			continue
		}

		p.line = append(p.line, b)
		p.lineBytes++
	}
}

// Write implements io.Writer for chunk-by-chunk transport integration. It feeds
// data to the parser and discards the per-call Result; use handler options to
// receive events during io.Copy.
func (p *Parser) Write(data []byte) (int, error) {
	p.feed(data, nil)
	return len(data), nil
}

// Finish flushes a final line that has no trailing LF and returns its events.
// It is safe to call once after the complete stream has been fed.
func (p *Parser) Finish() Result {
	var result Result
	if p.lineBytes > 0 || p.tooLong {
		p.finishLine(p.offset, &result)
	}
	return result
}

// EOFSeen reports whether a well-formed # EOF marker has been consumed.
func (p *Parser) EOFSeen() bool {
	return p.eofSeen
}

// Reset returns the parser to its initial stream state while retaining its
// configured line buffer and options.
func (p *Parser) Reset() {
	p.offset = 0
	p.lineNumber = 1
	p.lineStart = 0
	p.line = p.line[:0]
	p.lineBytes = 0
	p.tooLong = false
	p.familyName = ""
	p.familyType = ""
	p.hasFamily = false
	p.eofSeen = false
}

func (p *Parser) finishLine(endOffset int64, result *Result) {
	lineNumber := p.lineNumber
	startOffset := p.lineStart

	if p.tooLong {
		error := makeLineError(
			ErrorLineTooLong,
			ErrLineTooLong,
			lineNumber,
			startOffset,
			endOffset,
			p.config.MaxLineBytes,
			"line length exceeds configured limit of %d bytes",
			p.config.MaxLineBytes,
		)
		p.addError(result, error)
		p.resetLine(endOffset)
		return
	}

	line := p.line
	if len(line) > 0 && line[len(line)-1] == '\r' {
		line = line[:len(line)-1]
	}

	metadata, sample, parseError := parseLine(line, startOffset, lineNumber)
	if parseError != nil {
		parseError.EndOffset = endOffset
		p.addError(result, *parseError)
		p.resetLine(endOffset)
		return
	}

	if metadata != nil {
		if conflict := p.acceptMetadata(metadata); conflict != nil {
			conflict.EndOffset = endOffset
			p.addError(result, *conflict)
			p.resetLine(endOffset)
			return
		}
		metadata.EndOffset = endOffset
		if result != nil {
			result.Metadata = append(result.Metadata, *metadata)
		}
		if p.config.OnMetadata != nil {
			p.config.OnMetadata(*metadata)
		}
	}

	if sample != nil {
		sample.EndOffset = endOffset
		sample.FamilyType = p.familyTypeFor(sample.Name)
		if result != nil {
			result.Samples = append(result.Samples, *sample)
		}
		if p.config.OnSample != nil {
			p.config.OnSample(*sample)
		}
	}

	p.resetLine(endOffset)
}

func (p *Parser) acceptMetadata(metadata *Metadata) *LineError {
	switch metadata.Kind {
	case MetadataType:
		if p.hasFamily && p.familyName == metadata.Family && p.familyType != metadata.Type {
			error := makeLineError(
				ErrorTypeConflict,
				ErrTypeConflict,
				metadata.LineNumber,
				metadata.StartOffset,
				metadata.EndOffset,
				int(metadata.Offset-metadata.StartOffset),
				"metric family %q already declared as %q, cannot redeclare as %q",
				metadata.Family,
				p.familyType,
				metadata.Type,
			)
			return &error
		}
		p.familyName = metadata.Family
		p.familyType = metadata.Type
		p.hasFamily = true
	case MetadataEOF:
		p.eofSeen = true
	}
	return nil
}

func (p *Parser) familyTypeFor(name string) string {
	if !p.hasFamily {
		return ""
	}
	if name == p.familyName {
		return p.familyType
	}
	for _, suffix := range []string{"_total", "_count", "_sum", "_bucket", "_info", "_created"} {
		if len(name) > len(suffix) && name[len(name)-len(suffix):] == suffix {
			if name[:len(name)-len(suffix)] == p.familyName {
				return p.familyType
			}
		}
	}
	return ""
}

func (p *Parser) resetLine(endOffset int64) {
	p.line = p.line[:0]
	p.lineBytes = 0
	p.tooLong = false
	p.lineStart = endOffset
	p.lineNumber++
}

func (p *Parser) addError(result *Result, lineError LineError) {
	if result != nil {
		result.Errors = append(result.Errors, lineError)
	}
	if p.config.OnLineError != nil {
		p.config.OnLineError(lineError)
	}
}

// ParseBytes parses a complete text document and returns all collected events.
// It is the convenient whole-input counterpart to incremental Feed calls.
func ParseBytes(data []byte, options ...Option) Result {
	parser := NewParser(options...)
	result := parser.Feed(data)
	tail := parser.Finish()
	result.Samples = append(result.Samples, tail.Samples...)
	result.Metadata = append(result.Metadata, tail.Metadata...)
	result.Errors = append(result.Errors, tail.Errors...)
	return result
}

// Parse is a convenience wrapper returning the sample and rejected-line sets.
func Parse(data []byte, options ...Option) ([]Sample, []LineError) {
	result := ParseBytes(data, options...)
	return result.Samples, result.Errors
}

// ParseReader reads from reader in fixed-size chunks and parses the complete
// stream. For true constant-resident streaming with callbacks, construct a
// Parser and call Feed from the transport read loop.
func ParseReader(reader io.Reader, options ...Option) (Result, error) {
	parser := NewParser(options...)
	buffer := make([]byte, 4096)
	var result Result

	for {
		n, readErr := reader.Read(buffer)
		if n > 0 {
			chunkResult := parser.Feed(buffer[:n])
			result.Samples = append(result.Samples, chunkResult.Samples...)
			result.Metadata = append(result.Metadata, chunkResult.Metadata...)
			result.Errors = append(result.Errors, chunkResult.Errors...)
		}
		if readErr != nil {
			if readErr == io.EOF {
				break
			}
			return result, readErr
		}
	}

	tail := parser.Finish()
	result.Samples = append(result.Samples, tail.Samples...)
	result.Metadata = append(result.Metadata, tail.Metadata...)
	result.Errors = append(result.Errors, tail.Errors...)
	return result, nil
}
