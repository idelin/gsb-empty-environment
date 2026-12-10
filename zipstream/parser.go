package zipstream

import (
	"bytes"
	"encoding/binary"
	"errors"
	"hash"
	"hash/crc32"
	"io"
)

const (
	localFileSig      uint32 = 0x04034b50 // PK\x03\x04
	centralDirSig     uint32 = 0x02014b50 // PK\x01\x02
	eocdSig           uint32 = 0x06054b50 // PK\x05\x06
	zip64EOCDSig      uint32 = 0x06064b50 // PK\x06\x06
	zip64LocatorSig   uint32 = 0x07064b50 // PK\x06\x07
	dataDescriptorSig uint32 = 0x08074b50 // PK\x07\x08

	fileHeaderFixedLen           = 30
	descriptorUnsignedLen        = 12
	descriptorSignedLen          = 16
	zip64ExtraID          uint16 = 0x0001
	uint32Max                    = 1<<32 - 1

	defaultReadChunk = 32 << 10
	payloadOutBuf    = 16 << 10
	scanReserve      = 3

	// residentBufferBudget bounds the parser-owned input backing array after
	// compaction. Payload bytes are streamed (never accumulated); the only
	// variable metadata is the ZIP name/extra block, which is bounded by the
	// format's uint16 lengths and released once the header is consumed.
	residentBufferBudget = 64 << 10
)

// Entry describes one parsed local-file entry. Metadata is the verified
// final state after payload streaming and descriptor/header validation.
type Entry struct {
	// Index is the zero-based sequence number of the entry in the stream.
	Index int

	// Name is the raw entry name decoded as a Go string (UTF-8 bytes are
	// preserved when the UTF-8 flag is set).
	Name string

	// Method is the ZIP compression method: 0 for Store, 8 for Deflate.
	Method uint16

	// Flags is the raw general-purpose bit flag word. Bit 3 reports the
	// presence of a trailing data descriptor; bit 11 marks UTF-8 names.
	Flags uint16

	// CRC32 is the verified CRC-32 (IEEE) of the uncompressed payload.
	CRC32 uint32

	// CompressedSize is the verified number of compressed payload bytes.
	CompressedSize int64

	// UncompressedSize is the verified number of output payload bytes.
	UncompressedSize int64

	// HeaderOffset is the absolute stream offset of the local file header
	// signature (PK\x03\x04).
	HeaderOffset int64

	// NameOffset is the absolute offset of the first name byte.
	NameOffset int64

	// ExtraOffset is the absolute offset of the extra-field block.
	ExtraOffset int64

	// DataDescriptor reports whether general-purpose bit 3 was set.
	DataDescriptor bool

	// DescriptorSigned reports whether the trailing descriptor carried the
	// 0x08074b50 signature.
	DescriptorSigned bool

	// Zip64 reports whether lengths were taken from a 0x0001 ZIP64 extra.
	Zip64 bool

	// ModTime and ModDate are the raw MS-DOS timestamp fields.
	ModTime uint16
	ModDate uint16

	// Extra is a copy of the raw local extra-field block.
	Extra []byte
}

// Handler receives parser events.
//
// OnEntryStart is called once the local header (including name and extra)
// has been parsed and the path policy has accepted the name, before any
// payload byte is delivered. Returning an error aborts the parse and is
// returned to the caller of Feed/Finish unchanged.
//
// OnPayload delivers streamed (and, for Deflate entries, decompressed)
// bytes. The slice is valid only for the duration of the call; copy it if
// it must be retained. For Deflate entries these calls are emitted by an
// internal decompression goroutine in strict order; entry boundaries are
// synchronized with Feed/Finish, so all payload calls for an entry finish
// before OnEntryEnd is invoked.
//
// OnEntryEnd is called after every length and CRC validation has succeeded
// and carries the verified Entry.
type Handler interface {
	OnEntryStart(entry *Entry) error
	OnPayload(chunk []byte) error
	OnEntryEnd(entry *Entry) error
}

// NopHandler discards all events.
type NopHandler struct{}

// OnEntryStart implements Handler.
func (NopHandler) OnEntryStart(*Entry) error { return nil }

// OnPayload implements Handler.
func (NopHandler) OnPayload([]byte) error { return nil }

// OnEntryEnd implements Handler.
func (NopHandler) OnEntryEnd(*Entry) error { return nil }

// HandlerFunc adapts function fields to a Handler. Nil fields are skipped.
type HandlerFunc struct {
	Start   func(entry *Entry) error
	Payload func(chunk []byte) error
	End     func(entry *Entry) error
}

// OnEntryStart implements Handler.
func (h HandlerFunc) OnEntryStart(e *Entry) error {
	if h.Start != nil {
		return h.Start(e)
	}
	return nil
}

// OnPayload implements Handler.
func (h HandlerFunc) OnPayload(b []byte) error {
	if h.Payload != nil {
		return h.Payload(b)
	}
	return nil
}

// OnEntryEnd implements Handler.
func (h HandlerFunc) OnEntryEnd(e *Entry) error {
	if h.End != nil {
		return h.End(e)
	}
	return nil
}

// config holds parser options.
type config struct {
	strictPaths   bool
	nameValidator func(name string) error
}

// Option configures a Parser.
type Option func(*config)

// WithStrictPaths toggles the built-in traversal/absolute-path rejection.
// It defaults to true; disable only for trusted fixture corpora.
func WithStrictPaths(strict bool) Option {
	return func(c *config) { c.strictPaths = strict }
}

// WithNameValidator installs an additional name check run after the
// built-in path safety validation. Any returned error aborts the parse.
func WithNameValidator(fn func(name string) error) Option {
	return func(c *config) { c.nameValidator = fn }
}

type state uint8

const (
	stHeader state = iota
	stNameExtra
	stStoreKnown
	stStoreScan
	stScanCand
	stDeflate
	stDescriptor
	stTrailer
)

func (s state) name() string {
	switch s {
	case stHeader:
		return "local file header"
	case stNameExtra:
		return "file name and extra fields"
	case stStoreKnown:
		return "stored payload"
	case stStoreScan:
		return "stored payload / descriptor scan"
	case stScanCand:
		return "scanned data descriptor"
	case stDeflate:
		return "deflate payload"
	case stDescriptor:
		return "data descriptor"
	case stTrailer:
		return "central directory trailer"
	default:
		return "unknown"
	}
}

// storeScan carries the partial candidate descriptor found while scanning a
// length-less stored entry for its signed descriptor.
type storeScan struct {
	cand     [descriptorSignedLen]byte
	candN    int
	magicAbs int64
}

// Parser is an incremental sequential ZIP stream parser.
//
// A Parser is not safe for concurrent use by multiple Feed callers.
type Parser struct {
	cfg config
	h   Handler

	// Input queue. buf contains unprocessed bytes; base is the absolute
	// offset of buf[0]; head is the consumed index during the current drive.
	buf  []byte
	base int64
	head int
	fed  int64 // total bytes accepted via Feed/Write

	state state
	fatal error
	index int

	// Parsed local header.
	hdrOff      int64
	nameOff     int64
	extraOff    int64
	nameLen     int
	extraLen    int
	name        string
	extra       []byte
	flags       uint16
	method      uint16
	modTime     uint16
	modDate     uint16
	c32         uint32
	u32         uint32
	frontCRC    uint32
	frontCRCAbs int64
	frontCRCSet bool
	frontC      int64
	frontCAbs   int64
	frontCSet   bool
	frontU      int64
	frontUAbs   int64
	frontUSet   bool
	zip64       bool
	expectDesc  bool

	// Payload accounting / ground truth.
	payloadAbs int64
	crc        hash.Hash32
	gotC       int64
	gotU       int64
	actCRC     uint32
	actC       int64
	actU       int64
	remainC    int64
	// deflateBounded means the compressed length is known from the front
	// header (or ZIP64 extra), so exactly remainC bytes are fed.
	deflateBounded bool

	// Descriptor accumulation.
	descAbs    int64
	descBuf    [descriptorSignedLen]byte
	descN      int
	descNeed   int
	descSigned bool

	scan storeScan

	pump   *deflatePump
	decOut []byte
}

// NewParser creates a Parser delivering events to h. A nil handler uses
// [NopHandler].
func NewParser(h Handler, opts ...Option) *Parser {
	cfg := config{strictPaths: true}
	for _, opt := range opts {
		opt(&cfg)
	}
	if h == nil {
		h = NopHandler{}
	}
	return &Parser{
		cfg:    cfg,
		h:      h,
		state:  stHeader,
		decOut: make([]byte, payloadOutBuf),
	}
}

// Feed accepts the next arbitrary byte chunk. Chunks may be as small as one
// byte and may split any structure. Feed processes all complete structures
// currently available and returns the first format/checksum/handler error
// with a precise offset. Once an error is returned the Parser is sticky;
// call Reset before reusing it.
func (p *Parser) Feed(chunk []byte) error {
	if p.fatal != nil {
		return p.fatal
	}
	if len(chunk) == 0 {
		return nil
	}
	p.fed += int64(len(chunk))

	if p.head > 0 {
		p.buf = append(p.buf[:0], p.buf[p.head:]...)
		p.base += int64(p.head)
		p.head = 0
	}
	p.buf = append(p.buf, chunk...)
	if err := p.drive(); err != nil {
		return err
	}
	p.compactBuffer()
	return nil
}

// compactBuffer discards the consumed prefix and releases oversized backing
// arrays so steady-state resident buffering stays within the bounded
// streaming budget regardless of the caller's chunk size.
func (p *Parser) compactBuffer() {
	if p.head == 0 {
		return
	}
	tail := p.buf[p.head:]
	p.base += int64(p.head)
	p.head = 0
	if cap(p.buf) > residentBufferBudget && len(tail) <= residentBufferBudget {
		compact := make([]byte, len(tail))
		copy(compact, tail)
		p.buf = compact
		return
	}
	p.buf = append(p.buf[:0], tail...)
}

// Write implements io.Writer so a Parser can be used as an incremental sink
// (for example io.Copy(parser, conn)). It returns len(chunk) on success.
func (p *Parser) Write(chunk []byte) (int, error) {
	if err := p.Feed(chunk); err != nil {
		return 0, err
	}
	return len(chunk), nil
}

// Finish signals that no more bytes will arrive. It validates that no
// structure is truncated and joins any in-flight decompression. It returns
// [*Error] with [ErrTruncated] at the end-of-stream offset when the stream
// ends mid-entry.
func (p *Parser) Finish() error {
	if p.fatal != nil {
		return p.fatal
	}

	if p.pump != nil {
		p.pump.pw.CloseWithError(io.ErrUnexpectedEOF)
		res := <-p.pump.resCh
		p.pump = nil
		if res.handlerErr != nil {
			p.fatal = res.handlerErr
			return res.handlerErr
		}
		if res.err != nil {
			if !errors.Is(res.err, io.ErrUnexpectedEOF) && !errors.Is(res.err, io.EOF) {
				err := mapPumpError(res, p.payloadAbs)
				p.fatal = err
				return err
			}
			// Incomplete deflate stream; the state check below reports truncation.
		} else if err := p.finishPump(res); err != nil {
			p.fatal = err
			return err
		}
	}

	if err := p.drive(); err != nil {
		p.fatal = err
		return err
	}

	switch p.state {
	case stHeader:
		if p.head < len(p.buf) {
			err := newError(p.fed, ErrTruncated,
				"stream ended with %d unprocessed byte(s) while expecting a local file header",
				len(p.buf)-p.head)
			p.fatal = err
			return err
		}
		return nil
	case stTrailer:
		return nil
	default:
		err := newError(p.fed, ErrTruncated,
			"stream ended inside entry %d while reading %s", p.index, p.state.name())
		p.fatal = err
		return err
	}
}

// Reset discards all parser state, buffers and offsets so the same Parser
// can process a fresh stream. The configured handler and options are kept.
func (p *Parser) Reset() {
	if p.pump != nil {
		p.pump.abort(io.ErrUnexpectedEOF)
	}
	cfg := p.cfg
	h := p.h
	out := p.decOut
	*p = Parser{
		cfg:    cfg,
		h:      h,
		state:  stHeader,
		decOut: out,
	}
}

// Parse reads r in fixed-size chunks and feeds them to p until EOF, then
// calls Finish. It is a convenience for callers that already have an
// io.Reader; arbitrary split behavior can be produced by wrapping r in a
// reader that returns smaller buffers.
func Parse(r io.Reader, h Handler, opts ...Option) error {
	p := NewParser(h, opts...)
	buf := make([]byte, defaultReadChunk)
	for {
		n, err := r.Read(buf)
		if n > 0 {
			if feedErr := p.Feed(buf[:n]); feedErr != nil {
				return feedErr
			}
		}
		if err != nil {
			if errors.Is(err, io.EOF) {
				break
			}
			return err
		}
	}
	return p.Finish()
}

// drive runs the state machine over the current input buffer until a step
// needs more bytes or an error occurs.
func (p *Parser) drive() error {
	for {
		if err := p.pollPump(); err != nil {
			p.fatal = err
			p.cleanupPump()
			return err
		}

		if p.head >= len(p.buf) {
			return nil
		}

		before := p.state
		n, err := p.step(p.buf[p.head:], p.base+int64(p.head))
		if err != nil {
			p.fatal = err
			p.cleanupPump()
			return err
		}
		p.head += n
		if n == 0 && p.state == before {
			return nil
		}
	}
}

func (p *Parser) pollPump() error {
	if p.pump == nil {
		return nil
	}
	select {
	case res := <-p.pump.resCh:
		p.pump = nil
		return p.finishPump(res)
	default:
		return nil
	}
}

func (p *Parser) waitPump() error {
	if p.pump == nil {
		return nil
	}
	res := <-p.pump.resCh
	p.pump = nil
	return p.finishPump(res)
}

func (p *Parser) cleanupPump() {
	if p.pump != nil {
		p.pump.abort(io.ErrUnexpectedEOF)
		p.pump = nil
	}
}

func (p *Parser) finishPump(res pumpResult) error {
	if res.handlerErr != nil {
		return res.handlerErr
	}
	if res.err != nil {
		return mapPumpError(res, p.payloadAbs)
	}
	p.actCRC = res.crc
	p.actU = res.size
	p.actC = res.consumed
	if p.expectDesc {
		p.descAbs = p.payloadAbs + res.consumed
		p.descN = 0
		p.descNeed = 0
		p.descSigned = false
		p.state = stDescriptor
	} else {
		return p.verifyAndComplete(nil)
	}
	return nil
}

func (p *Parser) errAt(offset int64, kind error, format string, args ...any) error {
	return newError(offset, kind, format, args...)
}

func (p *Parser) step(avail []byte, abs int64) (int, error) {
	switch p.state {
	case stHeader:
		return p.stepHeader(avail, abs)
	case stNameExtra:
		return p.stepNameExtra(avail, abs)
	case stStoreKnown:
		return p.stepStoreKnown(avail, abs)
	case stStoreScan:
		return p.stepStoreScan(avail, abs)
	case stScanCand:
		return p.stepScanCand(avail, abs)
	case stDeflate:
		return p.stepDeflate(avail, abs)
	case stDescriptor:
		return p.stepDescriptor(avail, abs)
	case stTrailer:
		return len(avail), nil
	default:
		return 0, newError(abs, ErrBadHeader, "internal: unknown parser state %d", p.state)
	}
}

func (p *Parser) stepHeader(avail []byte, abs int64) (int, error) {
	if len(avail) < 4 {
		return 0, nil
	}
	sig := binary.LittleEndian.Uint32(avail[:4])
	switch sig {
	case localFileSig:
		if len(avail) < fileHeaderFixedLen {
			return 0, nil
		}
		p.hdrOff = abs
		p.flags = binary.LittleEndian.Uint16(avail[6:8])
		p.method = binary.LittleEndian.Uint16(avail[8:10])
		p.modTime = binary.LittleEndian.Uint16(avail[10:12])
		p.modDate = binary.LittleEndian.Uint16(avail[12:14])
		p.frontCRC = binary.LittleEndian.Uint32(avail[14:18])
		p.frontCRCAbs = abs + 14
		p.c32 = binary.LittleEndian.Uint32(avail[18:22])
		p.frontCAbs = abs + 18
		p.u32 = binary.LittleEndian.Uint32(avail[22:26])
		p.frontUAbs = abs + 22
		p.nameLen = int(binary.LittleEndian.Uint16(avail[26:28]))
		p.extraLen = int(binary.LittleEndian.Uint16(avail[28:30]))

		if p.flags&0x0001 != 0 {
			return 0, p.errAt(abs+6, ErrEncrypted, "general purpose bit 0 (encryption) is set")
		}
		if p.method != 0 && p.method != 8 {
			return 0, p.errAt(abs+8, ErrUnsupportedMethod, "compression method %d is not supported (want 0 Store or 8 Deflate)", p.method)
		}
		p.state = stNameExtra
		return fileHeaderFixedLen, nil
	case centralDirSig, eocdSig, zip64EOCDSig, zip64LocatorSig:
		// The sequential local-entry stream is complete; the remaining
		// bytes are the central directory / EOCD trailer that a forward-only
		// gateway is not supposed to depend on. Consume and ignore them.
		p.state = stTrailer
		return 4, nil
	default:
		return 0, p.errAt(abs, ErrBadSignature, "expected local file header signature PK\\x03\\x04 but found %#08x", sig)
	}
}

func (p *Parser) stepNameExtra(avail []byte, abs int64) (int, error) {
	need := p.nameLen + p.extraLen
	if len(avail) < need {
		return 0, nil
	}
	nameBytes := avail[:p.nameLen]
	extraBytes := avail[p.nameLen:need]
	p.nameOff = abs
	p.extraOff = abs + int64(p.nameLen)
	p.name = string(nameBytes)
	p.extra = append([]byte(nil), extraBytes...)

	if p.cfg.strictPaths {
		if compOff, err := ValidateName(p.name); err != nil {
			return 0, p.errAt(p.nameOff+int64(compOff), ErrUnsafePath,
				"entry name %q violates path safety: %v", p.name, err)
		}
	}
	if p.cfg.nameValidator != nil {
		if err := p.cfg.nameValidator(p.name); err != nil {
			return 0, err
		}
	}

	zipUSize, zipCSize, zip64, err := parseLocalExtra(extraBytes, p.c32, p.u32, p.extraOff)
	if err != nil {
		return 0, err
	}
	p.zip64 = zip64
	p.frontCRCSet = p.frontCRC != 0
	if p.c32 == uint32Max {
		if !zip64 {
			return 0, p.errAt(p.extraOff, ErrBadExtra,
				"compressed size field is 0xFFFFFFFF but no ZIP64 (0x0001) extra field provides 64-bit length")
		}
		p.frontC = zipCSize
		p.frontCSet = true
	} else {
		p.frontC = int64(p.c32)
		p.frontCSet = p.c32 != 0
	}
	if p.u32 == uint32Max {
		if !zip64 {
			return 0, p.errAt(p.extraOff, ErrBadExtra,
				"uncompressed size field is 0xFFFFFFFF but no ZIP64 (0x0001) extra field provides 64-bit length")
		}
		p.frontU = zipUSize
		p.frontUSet = true
	} else {
		p.frontU = int64(p.u32)
		p.frontUSet = p.u32 != 0
	}

	start := &Entry{
		Index:        p.index,
		Name:         p.name,
		Method:       p.method,
		Flags:        p.flags,
		HeaderOffset: p.hdrOff,
		NameOffset:   p.nameOff,
		ExtraOffset:  p.extraOff,
		Zip64:        p.zip64,
		ModTime:      p.modTime,
		ModDate:      p.modDate,
		Extra:        append([]byte(nil), p.extra...),
	}
	if err := p.h.OnEntryStart(start); err != nil {
		return 0, err
	}

	p.payloadAbs = abs + int64(need)
	p.crc = crc32.NewIEEE()
	p.gotC = 0
	p.gotU = 0
	p.actCRC = 0
	p.actC = 0
	p.actU = 0
	p.remainC = 0
	p.expectDesc = p.flags&0x0008 != 0
	p.scan = storeScan{}

	switch {
	case p.method == 0 && !p.expectDesc:
		p.remainC = p.frontC
		p.state = stStoreKnown
	case p.method == 0 && p.frontCSet:
		p.remainC = p.frontC
		p.state = stStoreKnown
	case p.method == 0:
		// Zero front lengths with a descriptor: delimit stored payload by
		// anchoring on the signed descriptor and validating CRC/sizes.
		p.state = stStoreScan
	default:
		// With a known front compressed length (including ZIP64) feed exactly
		// that range and use bulk input reads. Without it (e.g. archive/zip
		// streaming output with zero front fields) rely on the self-delimiting
		// deflate stream and exact byte counting.
		p.deflateBounded = p.frontCSet
		p.remainC = p.frontC
		p.pump = startDeflatePump(p.h, p.decOut, p.deflateBounded)
		p.state = stDeflate
	}
	return need, nil
}

func (p *Parser) stepStoreKnown(avail []byte, abs int64) (int, error) {
	take := int64(len(avail))
	if take > p.remainC {
		take = p.remainC
	}
	if take > 0 {
		b := avail[:take]
		p.crc.Write(b)
		p.gotC += take
		p.gotU += take
		if err := p.h.OnPayload(b); err != nil {
			return 0, err
		}
		p.remainC -= take
	}
	if p.remainC == 0 {
		if err := p.afterPayload(abs + take); err != nil {
			return int(take), err
		}
	}
	return int(take), nil
}

func (p *Parser) afterPayload(nextAbs int64) error {
	p.actCRC = p.crc.Sum32()
	p.actC = p.gotC
	p.actU = p.gotU
	if p.expectDesc {
		p.descAbs = nextAbs
		p.descN = 0
		p.descNeed = 0
		p.descSigned = false
		p.state = stDescriptor
		return nil
	}
	return p.verifyAndComplete(nil)
}

// stepStoreScan searches a length-less stored entry for a valid signed data
// descriptor. The full window is scanned for a complete magic; when none is
// present the last three bytes are withheld (not emitted) so a magic prefix
// split across Feed boundaries is reassembled by the input buffer.
func (p *Parser) stepStoreScan(avail []byte, abs int64) (int, error) {
	idx := bytes.Index(avail, dataDescriptorMagicBytes())
	if idx < 0 {
		if len(avail) <= scanReserve {
			return 0, nil
		}
		emitN := len(avail) - scanReserve
		if err := p.scanEmit(avail[:emitN]); err != nil {
			return 0, err
		}
		return emitN, nil
	}

	if idx > 0 {
		if err := p.scanEmit(avail[:idx]); err != nil {
			return 0, err
		}
	}
	magicAbs := abs + int64(idx)
	candidate := avail[idx:]
	if len(candidate) >= descriptorSignedLen {
		cand := candidate[:descriptorSignedLen]
		if p.scanCandidateValid(cand) {
			d := parseDescriptor(cand, magicAbs, true)
			p.actCRC = p.crc.Sum32()
			p.actC = p.gotC
			p.actU = p.gotU
			if err := p.verifyAndComplete(&d); err != nil {
				return idx + descriptorSignedLen, err
			}
			return idx + descriptorSignedLen, nil
		}
		// Coincidental magic inside payload: treat the candidate as payload
		// and let the outer loop resume scanning the following bytes.
		if err := p.scanEmit(cand); err != nil {
			return 0, err
		}
		return idx + descriptorSignedLen, nil
	}

	p.scan = storeScan{magicAbs: magicAbs, candN: len(candidate)}
	copy(p.scan.cand[:], candidate)
	p.state = stScanCand
	return len(avail), nil
}

func (p *Parser) stepScanCand(avail []byte, abs int64) (int, error) {
	need := descriptorSignedLen - p.scan.candN
	take := len(avail)
	if take > need {
		take = need
	}
	if take > 0 {
		copy(p.scan.cand[p.scan.candN:], avail[:take])
		p.scan.candN += take
	}
	if p.scan.candN < descriptorSignedLen {
		return take, nil
	}
	cand := p.scan.cand[:]
	magicAbs := p.scan.magicAbs
	if !p.scanCandidateValid(cand) {
		if err := p.scanEmit(cand); err != nil {
			return take, err
		}
		p.scan = storeScan{}
		p.state = stStoreScan
		return take, nil
	}
	d := parseDescriptor(cand, magicAbs, true)
	p.actCRC = p.crc.Sum32()
	p.actC = p.gotC
	p.actU = p.gotU
	if err := p.verifyAndComplete(&d); err != nil {
		return take, err
	}
	return take, nil
}

func (p *Parser) scanCandidateValid(cand []byte) bool {
	if binary.LittleEndian.Uint32(cand[:4]) != dataDescriptorSig {
		return false
	}
	crc := binary.LittleEndian.Uint32(cand[4:8])
	csize := int64(binary.LittleEndian.Uint32(cand[8:12]))
	usize := int64(binary.LittleEndian.Uint32(cand[12:16]))
	return crc == p.crc.Sum32() && csize == p.gotC && usize == p.gotU
}

func (p *Parser) scanEmit(b []byte) error {
	if len(b) == 0 {
		return nil
	}
	p.crc.Write(b)
	p.gotC += int64(len(b))
	p.gotU += int64(len(b))
	return p.h.OnPayload(b)
}

func (p *Parser) stepDeflate(avail []byte, _ int64) (int, error) {
	if p.pump == nil {
		return 0, nil
	}
	if p.deflateBounded {
		take := int64(len(avail))
		if take > p.remainC {
			take = p.remainC
		}
		used := int64(0)
		if take > 0 {
			n, err := p.pump.pw.Write(avail[:take])
			used = int64(n)
			p.remainC -= used
			if err != nil {
				if waitErr := p.waitPump(); waitErr != nil {
					return int(used), waitErr
				}
				return int(used), nil
			}
		}
		if p.remainC > 0 {
			return int(take), nil
		}
		// The declared compressed range is fully fed; close the pipe and join
		// the pump so verified CRC/counts are ready for descriptor checks.
		_ = p.pump.pw.Close()
		if err := p.waitPump(); err != nil {
			return int(take), err
		}
		return int(take), nil
	}

	// Unbounded streaming convention (zero front lengths): the deflate
	// stream is self-delimiting and the bridge counts the exact boundary.
	n, err := p.pump.pw.Write(avail)
	if err != nil {
		if waitErr := p.waitPump(); waitErr != nil {
			return n, waitErr
		}
		// n bytes were handed to the decoder and equal the exact compressed
		// boundary; the remaining suffix starts at the descriptor/header.
		return n, nil
	}
	select {
	case res := <-p.pump.resCh:
		p.pump = nil
		if ferr := p.finishPump(res); ferr != nil {
			return n, ferr
		}
		return n, nil
	default:
		return len(avail), nil
	}
}

func (p *Parser) stepDescriptor(avail []byte, _ int64) (int, error) {
	used := 0
	if p.descNeed == 0 && p.descN < 4 {
		take := len(avail)
		if want := 4 - p.descN; take > want {
			take = want
		}
		copy(p.descBuf[p.descN:], avail[:take])
		p.descN += take
		used += take
		if p.descN < 4 {
			return used, nil
		}
		if binary.LittleEndian.Uint32(p.descBuf[:4]) == dataDescriptorSig {
			p.descSigned = true
			p.descNeed = descriptorSignedLen
		} else {
			p.descSigned = false
			p.descNeed = descriptorUnsignedLen
		}
	}
	if p.descN < p.descNeed {
		take := len(avail) - used
		if want := p.descNeed - p.descN; take > want {
			take = want
		}
		if take > 0 {
			copy(p.descBuf[p.descN:], avail[used:used+take])
			p.descN += take
			used += take
		}
	}
	if p.descN < p.descNeed {
		return used, nil
	}
	d := parseDescriptor(p.descBuf[:p.descNeed], p.descAbs, p.descSigned)
	if err := p.verifyAndComplete(&d); err != nil {
		return used, err
	}
	return used, nil
}

type descriptorInfo struct {
	signed bool
	crc    uint32
	csize  int64
	usize  int64
	crcOff int64
	cOff   int64
	uOff   int64
}

func parseDescriptor(buf []byte, abs int64, signed bool) descriptorInfo {
	if signed {
		return descriptorInfo{
			signed: true,
			crc:    binary.LittleEndian.Uint32(buf[4:8]),
			csize:  int64(binary.LittleEndian.Uint32(buf[8:12])),
			usize:  int64(binary.LittleEndian.Uint32(buf[12:16])),
			crcOff: abs + 4,
			cOff:   abs + 8,
			uOff:   abs + 12,
		}
	}
	return descriptorInfo{
		signed: false,
		crc:    binary.LittleEndian.Uint32(buf[0:4]),
		csize:  int64(binary.LittleEndian.Uint32(buf[4:8])),
		usize:  int64(binary.LittleEndian.Uint32(buf[8:12])),
		crcOff: abs,
		cOff:   abs + 4,
		uOff:   abs + 8,
	}
}

// verifyAndComplete cross-checks the ground-truth payload digest/counts
// against the data descriptor and any explicit front header fields, then
// emits OnEntryEnd and advances to the next local header.
func (p *Parser) verifyAndComplete(d *descriptorInfo) error {
	if d != nil {
		if d.crc != p.actCRC {
			return p.errAt(d.crcOff, ErrChecksum,
				"data descriptor CRC32 %08x disagrees with streamed payload CRC32 %08x", d.crc, p.actCRC)
		}
		if d.csize != p.actC {
			return p.errAt(d.cOff, ErrLengthMismatch,
				"data descriptor compressed size %d disagrees with observed %d", d.csize, p.actC)
		}
		if d.usize != p.actU {
			return p.errAt(d.uOff, ErrLengthMismatch,
				"data descriptor uncompressed size %d disagrees with observed %d", d.usize, p.actU)
		}
	}
	if p.frontCRCSet && p.frontCRC != p.actCRC {
		return p.errAt(p.frontCRCAbs, ErrChecksum,
			"local header CRC32 %08x disagrees with streamed payload CRC32 %08x", p.frontCRC, p.actCRC)
	}
	if p.frontCSet && p.frontC != p.actC {
		return p.errAt(p.frontCAbs, ErrLengthMismatch,
			"local header compressed size %d disagrees with observed %d", p.frontC, p.actC)
	}
	if p.frontUSet && p.frontU != p.actU {
		return p.errAt(p.frontUAbs, ErrLengthMismatch,
			"local header uncompressed size %d disagrees with observed %d", p.frontU, p.actU)
	}

	entry := &Entry{
		Index:            p.index,
		Name:             p.name,
		Method:           p.method,
		Flags:            p.flags,
		CRC32:            p.actCRC,
		CompressedSize:   p.actC,
		UncompressedSize: p.actU,
		HeaderOffset:     p.hdrOff,
		NameOffset:       p.nameOff,
		ExtraOffset:      p.extraOff,
		DataDescriptor:   p.expectDesc,
		DescriptorSigned: d != nil && d.signed,
		Zip64:            p.zip64,
		ModTime:          p.modTime,
		ModDate:          p.modDate,
		Extra:            append([]byte(nil), p.extra...),
	}
	if err := p.h.OnEntryEnd(entry); err != nil {
		return err
	}
	p.index++
	p.resetEntryState()
	p.state = stHeader
	return nil
}

func (p *Parser) resetEntryState() {
	p.name = ""
	p.extra = nil
	p.nameLen = 0
	p.extraLen = 0
	p.flags = 0
	p.method = 0
	p.c32 = 0
	p.u32 = 0
	p.frontCRC = 0
	p.frontCRCSet = false
	p.frontC = 0
	p.frontCSet = false
	p.frontU = 0
	p.frontUSet = false
	p.zip64 = false
	p.expectDesc = false
	p.payloadAbs = 0
	p.crc = nil
	p.gotC = 0
	p.gotU = 0
	p.actCRC = 0
	p.actC = 0
	p.actU = 0
	p.remainC = 0
	p.deflateBounded = false
	p.descAbs = 0
	p.descN = 0
	p.descNeed = 0
	p.descSigned = false
	p.scan = storeScan{}
}

// parseLocalExtra walks the local extra-field block. The ZIP64 tag 0x0001
// supplies 64-bit sizes in local-header order (uncompressed then compressed)
// whenever the corresponding 32-bit header field is 0xFFFFFFFF.
func parseLocalExtra(extra []byte, c32, u32 uint32, extraBase int64) (zipUSize, zipCSize int64, zip64 bool, err error) {
	pos := 0
	for len(extra)-pos >= 4 {
		tag := binary.LittleEndian.Uint16(extra[pos : pos+2])
		size := int(binary.LittleEndian.Uint16(extra[pos+2 : pos+4]))
		fieldBase := extraBase + int64(pos)
		pos += 4
		if size > len(extra)-pos {
			return 0, 0, false, newError(fieldBase, ErrBadExtra,
				"extra field tag 0x%04x declares %d bytes but only %d remain", tag, size, len(extra)-pos)
		}
		field := extra[pos : pos+size]
		pos += size
		if tag != zip64ExtraID {
			continue
		}
		zip64 = true
		z := field
		if u32 == uint32Max {
			if len(z) < 8 {
				return 0, 0, false, newError(fieldBase+4, ErrBadExtra,
					"ZIP64 extra lacks 64-bit uncompressed size")
			}
			zipUSize = int64(binary.LittleEndian.Uint64(z[:8]))
			z = z[8:]
		}
		if c32 == uint32Max {
			if len(z) < 8 {
				return 0, 0, false, newError(fieldBase+4, ErrBadExtra,
					"ZIP64 extra lacks 64-bit compressed size")
			}
			zipCSize = int64(binary.LittleEndian.Uint64(z[:8]))
		}
	}
	if len(extra)-pos != 0 {
		return 0, 0, false, newError(extraBase+int64(pos), ErrBadExtra,
			"extra block ends with %d stray byte(s)", len(extra)-pos)
	}
	return zipUSize, zipCSize, zip64, nil
}

func dataDescriptorMagicBytes() []byte {
	return []byte{0x50, 0x4b, 0x07, 0x08}
}

var _ io.Writer = (*Parser)(nil)
