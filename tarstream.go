// Package tarstream implements an incremental, allocation-bounded reader for
// POSIX ustar archives, including PAX extended headers and GNU long name
// headers.
//
// A Parser accepts input in arbitrary chunks. File payloads are returned as
// slices of the caller's input chunk, so data is never accumulated by the
// parser. Metadata that has to be interpreted (PAX records and GNU long names)
// is bounded by Options.MaxMetadataSize.
package tarstream

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"math"
	"strconv"
	"strings"
	"time"
)

const (
	// BlockSize is the fixed tar header and data alignment size.
	BlockSize = 512

	// MaxResidentBuffer is the maximum amount of parser-owned buffered data
	// used by the default configuration.
	MaxResidentBuffer = 64 * 1024

	// DefaultMaxEntrySize is the largest size representable by a conventional
	// 12-byte GNU/POSIX octal size field.
	DefaultMaxEntrySize int64 = 8*1024*1024*1024 - 1

	// DefaultMaxMetadataSize bounds one PAX or GNU long-name payload.
	DefaultMaxMetadataSize = 16 * 1024

	// DefaultMaxPAXRecords bounds the number of records in one PAX header.
	DefaultMaxPAXRecords = 256
)

// Format identifies the metadata extension used by an entry.
type Format uint8

const (
	FormatUnknown Format = iota
	FormatUSTAR
	FormatPAX
	FormatGNU
)

func (f Format) String() string {
	switch f {
	case FormatUSTAR:
		return "ustar"
	case FormatPAX:
		return "pax"
	case FormatGNU:
		return "gnu"
	default:
		return "unknown"
	}
}

// EventType describes an event emitted by Parser.Feed.
type EventType uint8

const (
	EventEntry EventType = iota + 1
	EventData
	EventEnd
)

const (
	// EventHeader and EventPayload are descriptive aliases.
	EventHeader  = EventEntry
	EventPayload = EventData
)

func (t EventType) String() string {
	switch t {
	case EventEntry:
		return "entry"
	case EventData:
		return "data"
	case EventEnd:
		return "end"
	default:
		return "unknown"
	}
}

// Entry is a decoded logical archive member. Internal PAX and GNU metadata
// headers are applied to this entry and are not emitted themselves.
//
// Linkname, Uid and Gid match the spelling used by archive/tar. LinkName, UID
// and GID are aliases kept for callers that prefer explicit names.
type Entry struct {
	Name     string
	Linkname string
	LinkName string
	Size     int64
	Mode     int64
	Uid      int
	Gid      int
	UID      int
	GID      int
	ModTime  time.Time
	Typeflag byte
	Uname    string
	Gname    string
	Devmajor int64
	Devminor int64

	// PAXRecords contains the effective global and local PAX attributes.
	PAXRecords map[string]string
	// Xattrs contains SCHILY.xattr.* and LIBARCHIVE.xattr.* values.
	Xattrs map[string]string

	HeaderSize   int64
	HeaderOffset int64
	DataOffset   int64
	Format       Format
}

// Header is an alias for Entry.
type Header = Entry

// Event is one incrementally decoded archive event.
type Event struct {
	Type   EventType
	Kind   EventType
	Offset int64
	Entry  *Entry
	Header *Entry
	Data   []byte
}

// ErrorKind classifies a protocol violation.
type ErrorKind uint8

const (
	KindChecksum ErrorKind = iota + 1
	KindHeader
	KindTruncatedHeader
	KindTruncatedBody
	KindMissingEndMarker
	KindSize
	KindMetadata
	KindPathTraversal
)

func (k ErrorKind) String() string {
	switch k {
	case KindChecksum:
		return "checksum"
	case KindHeader:
		return "header"
	case KindTruncatedHeader:
		return "truncated header"
	case KindTruncatedBody:
		return "truncated body"
	case KindMissingEndMarker:
		return "missing end marker"
	case KindSize:
		return "size"
	case KindMetadata:
		return "metadata"
	case KindPathTraversal:
		return "path traversal"
	default:
		return "unknown"
	}
}

// Sentinel errors are returned through *Error.Unwrap, so errors.Is works with
// both the specific sentinel and ErrInvalidArchive.
var (
	ErrInvalidArchive   = errors.New("tarstream: invalid archive")
	ErrChecksum         = errors.New("tarstream: header checksum mismatch")
	ErrInvalidHeader    = errors.New("tarstream: invalid header")
	ErrTruncatedHeader  = errors.New("tarstream: truncated header")
	ErrTruncatedBody    = errors.New("tarstream: truncated file body")
	ErrMissingEndMarker = errors.New("tarstream: missing end-of-archive marker")
	ErrSize             = errors.New("tarstream: invalid or excessive size")
	ErrInvalidMetadata  = errors.New("tarstream: invalid extended metadata")
	ErrPathTraversal    = errors.New("tarstream: unsafe archive path")
)

// Error reports the absolute byte location associated with a violation.
//
// Offset is the first byte of the malformed structure for header errors, and
// the current end-of-input position for truncated data and missing end
// markers. FieldOffset points at the precise header field when applicable.
// BodyOffset and ExpectedEnd describe the declared extent of a truncated body.
type Error struct {
	Kind         ErrorKind
	Code         ErrorKind
	Offset       int64
	StreamOffset int64
	HeaderOffset int64
	FieldOffset  int64
	BodyOffset   int64
	ExpectedEnd  int64
	ActualEnd    int64
	ExpectedSize int64
	ActualSize   int64
	Message      string
	Err          error
}

func (e *Error) Error() string {
	if e == nil {
		return "<nil>"
	}
	if e.Message != "" {
		return fmt.Sprintf("tarstream: %s at byte %d", e.Message, e.Offset)
	}
	if e.Err != nil {
		return fmt.Sprintf("%v at byte %d", e.Err, e.Offset)
	}
	return fmt.Sprintf("tarstream: %s at byte %d", e.Kind, e.Offset)
}

func (e *Error) Unwrap() error { return e.Err }

func (e *Error) Is(target error) bool {
	if target == ErrInvalidArchive {
		return true
	}
	if e.Err != nil && errors.Is(e.Err, target) {
		return true
	}
	return false
}

func (e *Error) ByteOffset() int64 { return e.Offset }
func (e *Error) Position() int64   { return e.Offset }

func newError(kind ErrorKind, offset, headerOffset int64, message string, sentinel error) *Error {
	return &Error{
		Kind:         kind,
		Code:         kind,
		Offset:       offset,
		StreamOffset: offset,
		HeaderOffset: headerOffset,
		Message:      message,
		Err:          sentinel,
	}
}

// Options controls parser resource limits. Zero values select the defaults.
// MaxFileSize and MaxMetaSize are accepted aliases for compatibility.
type Options struct {
	MaxEntrySize    int64
	MaxFileSize     int64
	MaxMetadataSize int
	MaxMetaSize     int
	MaxPAXRecords   int

	// AllowTrailingData permits non-zero bytes after the two zero blocks.
	// They are always ignored; this flag documents that policy and defaults
	// to true.
	AllowTrailingData bool
}

func DefaultOptions() Options {
	return Options{
		MaxEntrySize:    DefaultMaxEntrySize,
		MaxMetadataSize: DefaultMaxMetadataSize,
		MaxPAXRecords:   DefaultMaxPAXRecords,
	}
}

func normalizeOptions(in Options) Options {
	out := DefaultOptions()
	maxSize := in.MaxEntrySize
	if maxSize == 0 {
		maxSize = in.MaxFileSize
	}
	if maxSize > 0 {
		out.MaxEntrySize = maxSize
	}
	maxMeta := in.MaxMetadataSize
	if maxMeta == 0 {
		maxMeta = in.MaxMetaSize
	}
	if maxMeta > 0 {
		out.MaxMetadataSize = maxMeta
	}
	if in.MaxPAXRecords > 0 {
		out.MaxPAXRecords = in.MaxPAXRecords
	}
	return out
}

type parseState uint8

const (
	stateHeader parseState = iota
	stateBody
	statePadding
	stateEnded
	stateFailed
)

type metadataKind uint8

const (
	metaPAXLocal metadataKind = iota + 1
	metaPAXGlobal
	metaGNUName
	metaGNULink
)

type metadataBuffer struct {
	kind  metadataKind
	start int64
	size  int64
	buf   []byte
}

// Parser is a resumable, incremental tar decoder. It is not safe for
// concurrent use.
type Parser struct {
	opts Options

	pos   int64
	hdr   [BlockSize]byte
	hdrN  int
	state parseState

	entry       *Entry
	bodyStart   int64
	bodyRead    int64
	bodyRemain  int64
	padRemain   int
	entryFormat Format

	meta *metadataBuffer

	pendingName string
	pendingLink string
	paxGlobal   map[string]string
	paxLocal    map[string]string

	zeroSeen   bool
	zeroOffset int64
	failed     error
}

// NewParser constructs a parser. With no argument the documented defaults are
// used. Only the first Options value is considered.
func NewParser(opts ...Options) *Parser {
	o := DefaultOptions()
	if len(opts) != 0 {
		o = normalizeOptions(opts[0])
	}
	p := &Parser{opts: o}
	p.Reset()
	return p
}

// New and NewStreamParser are convenience aliases for NewParser.
func New(opts ...Options) *Parser             { return NewParser(opts...) }
func NewStreamParser(opts ...Options) *Parser { return NewParser(opts...) }
func NewReader(opts ...Options) *Parser       { return NewParser(opts...) }

// StreamParser, TarParser and Reader are aliases for Parser.
type StreamParser = Parser
type TarParser = Parser
type Reader = Parser

// Options returns the normalized limits used by p.
func (p *Parser) Options() Options { return p.opts }

// Position returns the number of bytes consumed from the input stream.
func (p *Parser) Position() int64 { return p.pos }

// Done reports whether the two-zero-block end marker has been consumed.
func (p *Parser) Done() bool { return p.state == stateEnded }

// Err returns the sticky protocol error, if any.
func (p *Parser) Err() error { return p.failed }

// Reset clears all parsing state, including a sticky error, while preserving
// options. The parser can be reused immediately.
func (p *Parser) Reset() {
	opts := p.opts
	*p = Parser{opts: opts}
	p.state = stateHeader
}

// Restart is an alias for Reset.
func (p *Parser) Restart() { p.Reset() }

// Feed supplies the next arbitrary input chunk and returns zero or more events.
// Data slices in returned events reference chunk and are valid until the caller
// reuses or modifies chunk.
func (p *Parser) Feed(chunk []byte) ([]Event, error) {
	if p.state == stateFailed {
		return nil, p.failed
	}
	var events []Event
	for len(chunk) != 0 {
		switch p.state {
		case stateHeader:
			n := BlockSize - p.hdrN
			if n > len(chunk) {
				n = len(chunk)
			}
			copy(p.hdr[p.hdrN:p.hdrN+n], chunk[:n])
			p.hdrN += n
			p.pos += int64(n)
			chunk = chunk[n:]
			if p.hdrN != BlockSize {
				continue
			}
			headerStart := p.pos - BlockSize
			var ev *Event
			var err error
			ev, err = p.finishHeader(headerStart)
			if err != nil {
				p.fail(err)
				return events, err
			}
			if ev != nil {
				events = append(events, *ev)
			}

		case stateBody:
			n := p.bodyRemain
			if int64(len(chunk)) < n {
				n = int64(len(chunk))
			}
			if n == 0 {
				if err := p.finishBody(); err != nil {
					p.fail(err)
					return events, err
				}
				continue
			}
			part := chunk[:int(n)]
			if p.meta != nil {
				p.meta.buf = append(p.meta.buf, part...)
			} else if p.entry != nil {
				events = append(events, Event{
					Type:   EventData,
					Kind:   EventData,
					Offset: p.pos,
					Entry:  p.entry,
					Header: p.entry,
					Data:   part,
				})
			}
			p.pos += n
			p.bodyRead += n
			p.bodyRemain -= n
			chunk = chunk[int(n):]
			if p.bodyRemain == 0 {
				if err := p.finishBody(); err != nil {
					p.fail(err)
					return events, err
				}
			}

		case statePadding:
			n := p.padRemain
			if n > len(chunk) {
				n = len(chunk)
			}
			p.pos += int64(n)
			p.padRemain -= n
			chunk = chunk[n:]
			if p.padRemain == 0 {
				p.state = stateHeader
			}

		case stateEnded:
			// EOF markers terminate the logical archive. Trailing bytes are
			// not part of the archive and are ignored.
			return events, nil

		case stateFailed:
			return events, p.failed
		}
	}
	return events, nil
}

// FeedChunk is an alias for Feed.
func (p *Parser) FeedChunk(chunk []byte) ([]Event, error) { return p.Feed(chunk) }

// Push is an alias for Feed.
func (p *Parser) Push(chunk []byte) ([]Event, error) { return p.Feed(chunk) }

// Append is an alias for Feed.
func (p *Parser) Append(chunk []byte) ([]Event, error) { return p.Feed(chunk) }

// Handler receives events from FeedTo.
type Handler func(Event) error

// FeedTo feeds chunk and invokes handler for every produced event. Unlike Feed,
// it does not retain an event slice for the caller. A handler error stops the
// call and is returned unchanged.
func (p *Parser) FeedTo(chunk []byte, handler Handler) error {
	events, err := p.Feed(chunk)
	if err != nil {
		return err
	}
	if handler == nil {
		return nil
	}
	for _, ev := range events {
		if err := handler(ev); err != nil {
			return err
		}
	}
	return nil
}

// Finish verifies that the input ended at a valid archive boundary: the
// current file body and padding are complete and the two zero blocks were seen.
// Finish is idempotent after a successful end marker.
func (p *Parser) Finish() error {
	if p.state == stateEnded {
		return nil
	}
	if p.state == stateFailed {
		return p.failed
	}

	var err *Error
	switch p.state {
	case stateHeader:
		if p.hdrN != 0 {
			err = newError(
				KindTruncatedHeader,
				p.pos-int64(p.hdrN),
				p.pos-int64(p.hdrN),
				fmt.Sprintf("header truncated: got %d of %d bytes", p.hdrN, BlockSize),
				ErrTruncatedHeader,
			)
			err.ActualEnd = p.pos
			err.ExpectedEnd = p.pos - int64(p.hdrN) + BlockSize
		} else if p.zeroSeen {
			err = newError(
				KindMissingEndMarker,
				p.zeroOffset+BlockSize,
				p.zeroOffset,
				"end-of-archive requires two zero blocks",
				ErrMissingEndMarker,
			)
			err.ExpectedEnd = p.zeroOffset + 2*BlockSize
			err.ActualEnd = p.pos
		} else {
			err = newError(
				KindMissingEndMarker,
				p.pos,
				p.pos,
				"end-of-archive marker not found",
				ErrMissingEndMarker,
			)
			err.ExpectedEnd = p.pos + 2*BlockSize
			err.ActualEnd = p.pos
		}
	case stateBody:
		err = newError(
			KindTruncatedBody,
			p.pos,
			p.entryOffset(),
			fmt.Sprintf("file body truncated: got %d of %d bytes", p.bodyRead, p.bodyRead+p.bodyRemain),
			ErrTruncatedBody,
		)
		err.BodyOffset = p.bodyStart
		err.ExpectedSize = p.bodyRead + p.bodyRemain
		err.ActualSize = p.bodyRead
		err.ExpectedEnd = p.bodyStart + p.bodyRead + p.bodyRemain
		err.ActualEnd = p.pos
	case statePadding:
		expectedSize := p.bodyRead
		err = newError(
			KindTruncatedBody,
			p.pos,
			p.entryOffset(),
			"file data padding truncated",
			ErrTruncatedBody,
		)
		err.BodyOffset = p.bodyStart
		err.ExpectedSize = expectedSize
		err.ActualSize = expectedSize
		err.ExpectedEnd = p.bodyStart + expectedSize + int64(p.padRemain)
		err.ActualEnd = p.pos
	}
	if err != nil {
		p.fail(err)
		return err
	}
	return nil
}

// Close is an alias for Finish.
func (p *Parser) Close() error { return p.Finish() }

// End is an alias for Finish.
func (p *Parser) End() error { return p.Finish() }

// Finalize is an alias for Finish.
func (p *Parser) Finalize() error { return p.Finish() }

func (p *Parser) fail(err error) {
	if p.failed == nil {
		p.failed = err
	}
	p.state = stateFailed
}

func (p *Parser) entryOffset() int64 {
	if p.entry != nil {
		return p.entry.HeaderOffset
	}
	return p.bodyStart - BlockSize
}

func (p *Parser) finishHeader(headerStart int64) (*Event, error) {
	h := p.hdr[:]
	allZero := true
	for _, b := range h {
		if b != 0 {
			allZero = false
			break
		}
	}
	if allZero {
		p.hdrN = 0
		if p.zeroSeen {
			p.state = stateEnded
			return &Event{
				Type:   EventEnd,
				Kind:   EventEnd,
				Offset: p.pos,
			}, nil
		}
		p.zeroSeen = true
		p.zeroOffset = headerStart
		return nil, nil
	}
	if p.zeroSeen {
		err := newError(
			KindMissingEndMarker,
			p.zeroOffset,
			p.zeroOffset,
			"non-zero block follows a single end-of-archive zero block",
			ErrMissingEndMarker,
		)
		err.ExpectedEnd = p.zeroOffset + 2*BlockSize
		err.ActualEnd = headerStart
		return nil, err
	}
	p.hdrN = 0

	hdr, err := parseHeader(h, headerStart, p.opts)
	if err != nil {
		return nil, err
	}

	p.bodyStart = headerStart + BlockSize
	p.bodyRead = 0
	p.entry = nil

	switch hdr.Typeflag {
	case 'x':
		return nil, p.beginMetadata(metaPAXLocal, hdr)
	case 'g':
		return nil, p.beginMetadata(metaPAXGlobal, hdr)
	case 'L':
		return nil, p.beginMetadata(metaGNUName, hdr)
	case 'K':
		return nil, p.beginMetadata(metaGNULink, hdr)
	}

	entry, err := p.makeEntry(hdr, headerStart)
	if err != nil {
		return nil, err
	}
	p.entry = entry
	p.bodyRemain = entry.Size
	p.padRemain = paddingFor(entry.Size)
	if entry.Size == 0 {
		p.state = stateHeader
	} else {
		p.state = stateBody
	}
	if p.padRemain != 0 {
		// A zero-length entry still has no padding. For non-zero entries the
		// body state transitions to padding when complete.
	}
	return &Event{
		Type:   EventEntry,
		Kind:   EventEntry,
		Offset: headerStart,
		Entry:  entry,
		Header: entry,
	}, nil
}

func (p *Parser) beginMetadata(kind metadataKind, hdr *Entry) error {
	if hdr.Size > int64(p.opts.MaxMetadataSize) {
		err := newError(
			KindMetadata,
			hdr.HeaderOffset,
			hdr.HeaderOffset,
			fmt.Sprintf("metadata payload is %d bytes; limit is %d", hdr.Size, p.opts.MaxMetadataSize),
			ErrInvalidMetadata,
		)
		err.ExpectedSize = hdr.Size
		err.FieldOffset = hdr.HeaderOffset + 124
		return err
	}
	p.meta = &metadataBuffer{
		kind:  kind,
		start: p.bodyStart,
		size:  hdr.Size,
		buf:   make([]byte, 0, int(hdr.Size)),
	}
	p.bodyRemain = hdr.Size
	p.padRemain = paddingFor(hdr.Size)
	if hdr.Size == 0 {
		if err := p.finishMetadata(); err != nil {
			p.meta = nil
			return err
		}
		if p.padRemain == 0 {
			p.state = stateHeader
		} else {
			p.state = statePadding
		}
	} else {
		p.state = stateBody
	}
	return nil
}

func (p *Parser) finishBody() error {
	if p.meta != nil {
		if err := p.finishMetadata(); err != nil {
			return err
		}
		p.meta = nil
	}
	if p.padRemain == 0 {
		p.state = stateHeader
	} else {
		p.state = statePadding
	}
	return nil
}

func (p *Parser) finishMetadata() error {
	m := p.meta
	if m == nil {
		return nil
	}
	switch m.kind {
	case metaPAXLocal:
		records, err := parsePAX(m.buf, m.start, p.opts.MaxPAXRecords)
		if err != nil {
			return err
		}
		p.paxLocal = mergeRecords(p.paxLocal, records)
	case metaPAXGlobal:
		records, err := parsePAX(m.buf, m.start, p.opts.MaxPAXRecords)
		if err != nil {
			return err
		}
		p.paxGlobal = mergeRecords(p.paxGlobal, records)
	case metaGNUName:
		name, err := parseGNULong(m.buf, m.start, "long name")
		if err != nil {
			return err
		}
		p.pendingName = name
	case metaGNULink:
		link, err := parseGNULong(m.buf, m.start, "long link name")
		if err != nil {
			return err
		}
		p.pendingLink = link
	}
	m.buf = nil
	return nil
}

func (p *Parser) makeEntry(hdr *Entry, headerStart int64) (*Entry, error) {
	if hdr.Size > p.opts.MaxEntrySize {
		err := newError(
			KindSize,
			headerStart,
			headerStart+124,
			fmt.Sprintf("entry size %d exceeds limit %d", hdr.Size, p.opts.MaxEntrySize),
			ErrSize,
		)
		err.ExpectedSize = hdr.Size
		return nil, err
	}

	effective := copyRecordMap(p.paxGlobal)
	effective = mergeRecords(effective, p.paxLocal)

	format := hdr.Format
	if len(effective) != 0 {
		format = FormatPAX
	}
	if p.pendingName != "" || p.pendingLink != "" {
		if format == FormatUnknown {
			format = FormatGNU
		}
	}

	name := hdr.Name
	link := hdr.Linkname
	if p.pendingName != "" {
		name = p.pendingName
	}
	if p.pendingLink != "" {
		link = p.pendingLink
	}
	if v, ok := effective["path"]; ok {
		name = v
	}
	if v, ok := effective["linkpath"]; ok {
		link = v
	}

	size := hdr.Size
	if v, ok := effective["size"]; ok {
		n, err := parsePAXDecimal(v, "size", headerStart+124)
		if err != nil {
			return nil, err
		}
		size = n
	}
	if size > p.opts.MaxEntrySize {
		err := newError(
			KindSize,
			headerStart,
			headerStart+124,
			fmt.Sprintf("entry size %d exceeds limit %d", size, p.opts.MaxEntrySize),
			ErrSize,
		)
		err.ExpectedSize = size
		return nil, err
	}
	if size < 0 {
		err := newError(KindSize, headerStart, headerStart+124, "negative entry size", ErrSize)
		err.ExpectedSize = size
		return nil, err
	}

	if err := validateArchivePath(name, headerStart, "entry name"); err != nil {
		return nil, err
	}
	if hdr.Typeflag == '1' {
		if err := validateArchivePath(link, headerStart, "hard link target"); err != nil {
			return nil, err
		}
	}

	entry := *hdr
	entry.Name = name
	entry.Linkname = link
	entry.LinkName = link
	entry.Size = size
	entry.HeaderOffset = headerStart
	entry.DataOffset = headerStart + BlockSize
	entry.PAXRecords = effective
	entry.Xattrs = xattrsFrom(effective)
	entry.Format = format

	applyPAXFields(&entry, effective)
	if err := validateArchivePath(entry.Name, headerStart, "entry name"); err != nil {
		return nil, err
	}
	if entry.Typeflag == '1' {
		if err := validateArchivePath(entry.LinkName, headerStart, "hard link target"); err != nil {
			return nil, err
		}
	}

	p.pendingName = ""
	p.pendingLink = ""
	p.paxLocal = nil
	return &entry, nil
}

func parseHeader(h []byte, headerStart int64, opts Options) (*Entry, error) {
	if len(h) != BlockSize {
		return nil, newError(KindHeader, headerStart, headerStart, "header is not 512 bytes", ErrInvalidHeader)
	}

	checksum, err := parseOctal(h[148:156], false)
	if err != nil {
		e := newError(KindChecksum, headerStart, headerStart, "checksum field is not a valid octal number", ErrChecksum)
		e.FieldOffset = headerStart + 148
		e.Err = ErrChecksum
		return nil, e
	}
	var unsigned uint64
	for i, b := range h {
		if i >= 148 && i < 156 {
			continue
		}
		unsigned += uint64(b)
	}
	if unsigned != uint64(checksum) {
		e := newError(
			KindChecksum,
			headerStart,
			headerStart,
			fmt.Sprintf("checksum mismatch: header says %d, computed %d", checksum, unsigned),
			ErrChecksum,
		)
		e.FieldOffset = headerStart + 148
		return nil, e
	}

	field := func(start, length int, name string, optional bool) (int64, error) {
		n, err := parseOctal(h[start:start+length], optional)
		if err != nil {
			e := newError(
				KindHeader,
				headerStart,
				headerStart,
				fmt.Sprintf("%s is not a valid octal field", name),
				ErrInvalidHeader,
			)
			e.FieldOffset = headerStart + int64(start)
			return 0, e
		}
		return n, nil
	}

	mode, err := field(100, 8, "mode", true)
	if err != nil {
		return nil, err
	}
	uid, err := field(108, 8, "uid", true)
	if err != nil {
		return nil, err
	}
	gid, err := field(116, 8, "gid", true)
	if err != nil {
		return nil, err
	}
	size, err := field(124, 12, "size", false)
	if err != nil {
		return nil, err
	}
	if size > opts.MaxEntrySize {
		e := newError(
			KindSize,
			headerStart,
			headerStart,
			fmt.Sprintf("entry size %d exceeds limit %d", size, opts.MaxEntrySize),
			ErrSize,
		)
		e.FieldOffset = headerStart + 124
		e.ExpectedSize = size
		return nil, e
	}
	mtime, err := field(136, 12, "mtime", true)
	if err != nil {
		return nil, err
	}
	devmajor, err := field(329, 8, "devmajor", true)
	if err != nil {
		return nil, err
	}
	devminor, err := field(337, 8, "devminor", true)
	if err != nil {
		return nil, err
	}

	typeflag := h[156]
	if typeflag == 0 {
		typeflag = '0'
	}
	magic := string(h[257:263])
	format := FormatUnknown
	if strings.HasPrefix(magic, "ustar") {
		format = FormatUSTAR
	}

	name := fieldString(h[0:100])
	prefix := ""
	if format == FormatUSTAR {
		prefix = fieldString(h[345:500])
	}
	if prefix != "" {
		name = prefix + "/" + name
	}
	linkname := fieldString(h[157:257])
	uname := fieldString(h[265:297])
	gname := fieldString(h[297:329])

	if uname == "" && magic == "ustar\x00" {
		uname = ""
	}
	_ = uname

	return &Entry{
		Name:         name,
		Linkname:     linkname,
		LinkName:     linkname,
		Size:         size,
		Mode:         mode,
		Uid:          int(uid),
		Gid:          int(gid),
		UID:          int(uid),
		GID:          int(gid),
		ModTime:      time.Unix(mtime, 0).UTC(),
		Typeflag:     typeflag,
		Uname:        uname,
		Gname:        gname,
		Devmajor:     devmajor,
		Devminor:     devminor,
		HeaderSize:   size,
		HeaderOffset: headerStart,
		DataOffset:   headerStart + BlockSize,
		Format:       format,
	}, nil
}

func parseOctal(b []byte, optional bool) (int64, error) {
	if len(b) == 0 {
		if optional {
			return 0, nil
		}
		return 0, errors.New("empty octal field")
	}
	i := 0
	for i < len(b) && (b[i] == ' ' || b[i] == 0) {
		i++
	}
	start := i
	for i < len(b) && b[i] >= '0' && b[i] <= '7' {
		i++
	}
	if start == i {
		if optional {
			for j := start; j < len(b); j++ {
				if b[j] != ' ' && b[j] != 0 {
					return 0, errors.New("invalid octal padding")
				}
			}
			return 0, nil
		}
		return 0, errors.New("missing octal digits")
	}
	for j := i; j < len(b); j++ {
		if b[j] != ' ' && b[j] != 0 {
			return 0, errors.New("invalid byte after octal digits")
		}
	}
	digits := string(b[start:i])
	n, err := strconv.ParseInt(digits, 8, 64)
	if err != nil {
		return 0, err
	}
	return n, nil
}

func fieldString(b []byte) string {
	if i := bytes.IndexByte(b, 0); i >= 0 {
		b = b[:i]
	}
	return string(b)
}

func paddingFor(size int64) int {
	if size < 0 {
		return 0
	}
	rem := size % BlockSize
	if rem == 0 {
		return 0
	}
	return int(BlockSize - rem)
}

func parsePAX(data []byte, base int64, maxRecords int) (map[string]string, error) {
	out := make(map[string]string)
	i := 0
	for i < len(data) {
		// A PAX stream may carry NUL padding after its last record.
		if data[i] == 0 {
			for j := i; j < len(data); j++ {
				if data[j] != 0 {
					err := newError(KindMetadata, base+int64(j), base, "non-zero byte after PAX padding", ErrInvalidMetadata)
					return nil, err
				}
			}
			break
		}
		sp := bytes.IndexByte(data[i:], ' ')
		if sp < 0 {
			err := newError(KindMetadata, base+int64(i), base, "PAX record lacks a length separator", ErrInvalidMetadata)
			return nil, err
		}
		lengthStr := string(data[i : i+sp])
		if lengthStr == "" {
			err := newError(KindMetadata, base+int64(i), base, "PAX record has an empty length", ErrInvalidMetadata)
			return nil, err
		}
		for _, c := range lengthStr {
			if c < '0' || c > '9' {
				err := newError(KindMetadata, base+int64(i), base, "PAX record length is not decimal", ErrInvalidMetadata)
				return nil, err
			}
		}
		length64, err := strconv.ParseInt(lengthStr, 10, 64)
		if err != nil || length64 <= int64(sp)+2 || length64 > int64(len(data)-i) {
			err := newError(KindMetadata, base+int64(i), base, "PAX record has an invalid length", ErrInvalidMetadata)
			return nil, err
		}
		length := int(length64)
		rec := data[i : i+length]
		if rec[length-1] != '\n' {
			err := newError(KindMetadata, base+int64(i), base, "PAX record is not newline terminated", ErrInvalidMetadata)
			return nil, err
		}
		body := rec[sp+1 : length-1]
		eq := bytes.IndexByte(body, '=')
		if eq <= 0 {
			err := newError(KindMetadata, base+int64(i+sp+1), base, "PAX record lacks key/value separator", ErrInvalidMetadata)
			return nil, err
		}
		key := string(body[:eq])
		if key == "" || bytes.IndexByte(body[:eq], 0) >= 0 {
			err := newError(KindMetadata, base+int64(i+sp+1), base, "PAX record has an invalid key", ErrInvalidMetadata)
			return nil, err
		}
		value := string(body[eq+1:])
		if bytes.IndexByte(body[eq+1:], 0) >= 0 {
			err := newError(KindMetadata, base+int64(i+sp+1+eq+1), base, "PAX record has a NUL in its value", ErrInvalidMetadata)
			return nil, err
		}
		out[key] = value
		if maxRecords > 0 && len(out) > maxRecords {
			err := newError(KindMetadata, base+int64(i), base, "too many PAX records", ErrInvalidMetadata)
			return nil, err
		}
		i += length
	}
	return out, nil
}

func parsePAXDecimal(v, field string, offset int64) (int64, error) {
	if v == "" {
		return 0, newError(KindMetadata, offset, offset, "empty PAX "+field, ErrInvalidMetadata)
	}
	for _, c := range v {
		if c < '0' || c > '9' {
			return 0, newError(KindMetadata, offset, offset, "PAX "+field+" is not decimal", ErrInvalidMetadata)
		}
	}
	n, err := strconv.ParseInt(v, 10, 64)
	if err != nil {
		return 0, newError(KindMetadata, offset, offset, "PAX "+field+" is out of range", ErrInvalidMetadata)
	}
	return n, nil
}

func parseGNULong(data []byte, base int64, what string) (string, error) {
	if len(data) == 0 {
		return "", newError(KindMetadata, base, base, what+" is empty", ErrInvalidMetadata)
	}
	if i := bytes.IndexByte(data, 0); i >= 0 {
		// GNU writers NUL-terminate and do not put non-NUL bytes after it.
		for j := i + 1; j < len(data); j++ {
			if data[j] != 0 {
				return "", newError(KindMetadata, base+int64(j), base, "non-NUL byte after "+what, ErrInvalidMetadata)
			}
		}
		data = data[:i]
	}
	if len(data) == 0 {
		return "", newError(KindMetadata, base, base, what+" is empty", ErrInvalidMetadata)
	}
	if bytes.IndexByte(data, 0) >= 0 {
		return "", newError(KindMetadata, base, base, what+" contains NUL", ErrInvalidMetadata)
	}
	return string(data), nil
}

func mergeRecords(dst, src map[string]string) map[string]string {
	if len(src) == 0 {
		return dst
	}
	if dst == nil {
		dst = make(map[string]string, len(src))
	}
	for k, v := range src {
		dst[k] = v
	}
	return dst
}

func copyRecordMap(src map[string]string) map[string]string {
	if len(src) == 0 {
		return nil
	}
	dst := make(map[string]string, len(src))
	for k, v := range src {
		dst[k] = v
	}
	return dst
}

func xattrsFrom(records map[string]string) map[string]string {
	var dst map[string]string
	for k, v := range records {
		if strings.HasPrefix(k, "SCHILY.xattr.") || strings.HasPrefix(k, "LIBARCHIVE.xattr.") {
			if dst == nil {
				dst = make(map[string]string)
			}
			dst[k] = v
		}
	}
	return dst
}

func applyPAXFields(e *Entry, records map[string]string) {
	if v, ok := records["mode"]; ok {
		if n, err := parsePAXDecimal(v, "mode", e.HeaderOffset+100); err == nil {
			e.Mode = n
		}
	}
	if v, ok := records["uid"]; ok {
		if n, err := parsePAXDecimal(v, "uid", e.HeaderOffset+108); err == nil {
			e.Uid, e.UID = int(n), int(n)
		}
	}
	if v, ok := records["gid"]; ok {
		if n, err := parsePAXDecimal(v, "gid", e.HeaderOffset+116); err == nil {
			e.Gid, e.GID = int(n), int(n)
		}
	}
	if v, ok := records["uname"]; ok {
		e.Uname = v
	}
	if v, ok := records["gname"]; ok {
		e.Gname = v
	}
	if v, ok := records["devmajor"]; ok {
		if n, err := parsePAXDecimal(v, "devmajor", e.HeaderOffset+329); err == nil {
			e.Devmajor = n
		}
	}
	if v, ok := records["devminor"]; ok {
		if n, err := parsePAXDecimal(v, "devminor", e.HeaderOffset+337); err == nil {
			e.Devminor = n
		}
	}
	if v, ok := records["mtime"]; ok {
		if t, err := parsePAXTime(v); err == nil {
			e.ModTime = t
		}
	}
}

func parsePAXTime(v string) (time.Time, error) {
	// PAX allows fractional seconds. Use integer arithmetic for the common
	// whole-second form and ParseFloat only for fractional forms.
	if !strings.ContainsAny(v, ".eE") {
		n, err := strconv.ParseInt(v, 10, 64)
		if err != nil {
			return time.Time{}, err
		}
		return time.Unix(n, 0).UTC(), nil
	}
	f, err := strconv.ParseFloat(v, 64)
	if err != nil || math.IsNaN(f) || math.IsInf(f, 0) {
		return time.Time{}, errors.New("invalid PAX time")
	}
	sec := math.Floor(f)
	nsec := int64(math.Round((f - sec) * 1e9))
	return time.Unix(int64(sec), nsec).UTC(), nil
}

func validateArchivePath(name string, offset int64, what string) error {
	if name == "" {
		return newError(KindPathTraversal, offset, offset, what+" is empty", ErrPathTraversal)
	}
	if strings.IndexByte(name, 0) >= 0 {
		return newError(KindPathTraversal, offset, offset, what+" contains NUL", ErrPathTraversal)
	}
	if strings.HasPrefix(name, "/") || strings.HasPrefix(name, "\\") {
		return newError(KindPathTraversal, offset, offset, what+" is absolute", ErrPathTraversal)
	}
	if len(name) >= 2 && name[1] == ':' &&
		((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= 'a' && name[0] <= 'z')) {
		return newError(KindPathTraversal, offset, offset, what+" has a drive letter", ErrPathTraversal)
	}
	if strings.Contains(name, "\\") {
		return newError(KindPathTraversal, offset, offset, what+" contains a backslash", ErrPathTraversal)
	}
	for _, part := range strings.Split(name, "/") {
		if part == ".." {
			return newError(KindPathTraversal, offset, offset, what+" traverses a parent directory", ErrPathTraversal)
		}
	}
	return nil
}

// Record is an entry plus its fully accumulated payload, produced by the
// convenience whole-input helpers.
type Record struct {
	Entity *Entry
	Header *Entry
	Entry  *Entry
	Data   []byte
}

// File is an alias for Record.
type File = Record

// ParseBytes decodes an entire archive. The streaming Parser is preferable for
// large inputs because this helper necessarily retains all payload bytes.
func ParseBytes(data []byte) ([]Record, error) {
	return ParseReader(bytes.NewReader(data))
}

// ParseAll is an alias for ParseBytes.
func ParseAll(data []byte) ([]Record, error) { return ParseBytes(data) }

// Decode is an alias for ParseReader.
func Decode(r io.Reader) ([]Record, error) { return ParseReader(r) }

// ParseReader decodes an entire archive from r. It feeds 4 KiB chunks to the
// streaming parser and accumulates entry payloads for convenience.
func ParseReader(r io.Reader) ([]Record, error) {
	p := NewParser()
	var records []Record
	current := -1
	buf := make([]byte, 4096)
	for {
		n, err := r.Read(buf)
		if n > 0 {
			events, feedErr := p.Feed(buf[:n])
			for _, ev := range events {
				switch ev.Type {
				case EventEntry:
					records = append(records, Record{
						Entity: ev.Entry,
						Header: ev.Entry,
						Entry:  ev.Entry,
					})
					current = len(records) - 1
				case EventData:
					if current >= 0 {
						records[current].Data = append(records[current].Data, ev.Data...)
					}
				}
			}
			if feedErr != nil {
				return records, feedErr
			}
		}
		if err == io.EOF {
			break
		}
		if err != nil {
			return records, err
		}
	}
	if err := p.Finish(); err != nil {
		return records, err
	}
	return records, nil
}
