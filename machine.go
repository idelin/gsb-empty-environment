package recover

import (
	"errors"
	"fmt"
)

// ErrFinished is returned by Write after Finish (or Close) has ended the
// stream. A Machine processes exactly one contiguous stream.
var ErrFinished = errors.New("recover: machine is finished")

// DamageKind classifies a reported stream damage event.
type DamageKind string

const (
	// DamageOrphanMiddle: a SegmentMiddle header with no open first record.
	DamageOrphanMiddle DamageKind = "orphan_middle"
	// DamageOrphanTail: a SegmentLast header with no open first record.
	DamageOrphanTail DamageKind = "orphan_tail"
	// DamageLengthOutOfPage: a header declares a segment whose header plus
	// payload would cross the current 32 KiB physical page boundary.
	DamageLengthOutOfPage DamageKind = "length_out_of_page"
	// DamageChecksum: the masked CRC-32 of a completed segment does not match.
	DamageChecksum DamageKind = "checksum_mismatch"
	// DamageSequence: the segment-type sequence is interrupted (for example a
	// First/Single while a previous record is still open).
	DamageSequence DamageKind = "sequence_interrupted"
	// DamageRecordTooLarge: assembling the record would exceed MaxRecordBytes.
	DamageRecordTooLarge DamageKind = "record_too_large"
	// DamageFragmentTooLarge: a header payload length exceeds MaxFragmentPayload.
	DamageFragmentTooLarge DamageKind = "fragment_too_large"
	// DamageBadHeader: the 7-byte header carries an unknown segment type.
	DamageBadHeader DamageKind = "bad_header"
	// DamageTruncated: the stream ended while a logical record was open.
	DamageTruncated DamageKind = "truncated_record"
	// DamageTruncatedHeader: the stream ended in the middle of a 7-byte header.
	DamageTruncatedHeader DamageKind = "truncated_header"
)

// String returns the stable textual identifier of the damage kind.
func (k DamageKind) String() string { return string(k) }

// Config controls the paging grid and the bounded assembly resources.
//
// The zero value is not used directly; construct one with DefaultConfig or
// use the functional options passed to New.
type Config struct {
	// PageSize is the physical page size in bytes. Production streams use
	// PageSize (32 KiB); the field is exposed only for focused tests.
	PageSize int

	// MaxRecordBytes is the maximum assembled size of one logical record.
	// It is clamped to at most DefaultMaxRecordBytes (128 KiB).
	MaxRecordBytes int

	// MaxFragmentPayload is the maximum payload length accepted in one
	// segment. It is clamped to PageSize-HeaderSize so every valid segment is
	// page-contained.
	MaxFragmentPayload int

	// ChecksumMask is the fixed XOR mask applied to the CRC-32 checksum.
	ChecksumMask uint32
}

// DefaultConfig returns the production configuration: 32 KiB pages, a 128 KiB
// per-record assembly quota, page-sized fragments and the default mask.
func DefaultConfig() Config {
	return Config{
		PageSize:           PageSize,
		MaxRecordBytes:     DefaultMaxRecordBytes,
		MaxFragmentPayload: PageSize - HeaderSize,
		ChecksumMask:       DefaultChecksumMask,
	}
}

// Option configures a Machine or StreamWriter.
type Option func(*Config)

// WithPageSize overrides the physical page size. Production code should not
// change the 32 KiB default.
func WithPageSize(size int) Option {
	return func(c *Config) { c.PageSize = size }
}

// WithMaxRecordBytes sets the per-logical-record assembly quota. Values above
// DefaultMaxRecordBytes are clamped to 128 KiB by New.
func WithMaxRecordBytes(bytes int) Option {
	return func(c *Config) { c.MaxRecordBytes = bytes }
}

// WithMaxFragmentPayload sets the per-segment payload cap. Values above
// PageSize-HeaderSize are clamped by New.
func WithMaxFragmentPayload(bytes int) Option {
	return func(c *Config) { c.MaxFragmentPayload = bytes }
}

// WithChecksumMask sets the masked-checksum XOR key. Both the producer
// (StreamWriter/AppendSegment) and the recovery Machine must use the same
// mask.
func WithChecksumMask(mask uint32) Option {
	return func(c *Config) { c.ChecksumMask = mask }
}

// normalizeConfig fills defaults and enforces the resource bounds.
func normalizeConfig(cfg Config) Config {
	out := DefaultConfig()
	if cfg.PageSize >= HeaderSize {
		out.PageSize = cfg.PageSize
	}
	if cfg.MaxRecordBytes > 0 {
		out.MaxRecordBytes = cfg.MaxRecordBytes
	}
	if out.MaxRecordBytes > DefaultMaxRecordBytes {
		out.MaxRecordBytes = DefaultMaxRecordBytes
	}
	if cfg.MaxFragmentPayload >= 0 {
		out.MaxFragmentPayload = cfg.MaxFragmentPayload
	}
	if limit := out.PageSize - HeaderSize; out.MaxFragmentPayload > limit {
		out.MaxFragmentPayload = limit
	}
	if cfg.ChecksumMask != 0 {
		out.ChecksumMask = cfg.ChecksumMask
	}
	return out
}

// validateConfig rejects a configuration that cannot describe the stream.
func validateConfig(cfg Config) error {
	if cfg.PageSize < HeaderSize {
		return fmt.Errorf("recover: PageSize must be at least %d bytes, got %d", HeaderSize, cfg.PageSize)
	}
	if cfg.MaxRecordBytes < 1 || cfg.MaxRecordBytes > DefaultMaxRecordBytes {
		return fmt.Errorf("recover: MaxRecordBytes must be in [1, %d], got %d", DefaultMaxRecordBytes, cfg.MaxRecordBytes)
	}
	if cfg.MaxFragmentPayload < 0 || cfg.MaxFragmentPayload > cfg.PageSize-HeaderSize {
		return fmt.Errorf("recover: MaxFragmentPayload must be in [0, %d], got %d", cfg.PageSize-HeaderSize, cfg.MaxFragmentPayload)
	}
	return nil
}

// Record is one fully reassembled logical record.
//
// When delivered through the Machine record handler, Data aliases the
// Machine's internal assembly buffer and is valid only for the duration of
// the callback. Retain it with append([]byte(nil), rec.Data...) or use
// DecodeAll/DecodeBytes, which return owned copies.
type Record struct {
	// Index is the 1-based ordinal of the emitted record within the stream.
	Index uint64
	// Data is the concatenated payload of all segments.
	Data []byte
	// Start is the absolute stream offset of the first segment header.
	Start int64
	// End is the absolute stream offset one past the last segment end.
	End int64
	// Segments is the number of segments that formed the record.
	Segments int
}

// Damage describes one detected fault and the exact byte range involved.
// All offsets are absolute positions in the fed byte stream and are therefore
// independent of how the stream was chunked into Write calls.
type Damage struct {
	// Kind is the classified fault.
	Kind DamageKind
	// Page is the zero-based physical page containing the fault.
	Page int64
	// Offset is the exclusive stream cursor at the moment the fault was
	// raised (bytes fed/consumed so far).
	Offset int64
	// Start/End are the precise damaged record-or-segment range, [Start,End).
	Start int64
	End   int64
	// SkipStart/SkipEnd describe the bytes discarded while realigning: the
	// state machine ignores [SkipStart,SkipEnd) and resumes parsing at
	// SkipEnd, which is always a 32 KiB (or configured PageSize) boundary.
	SkipStart int64
	SkipEnd   int64
	// Segment is the type of the offending header, when known.
	Segment SegmentType
	// DeclaredLen is the payload length carried by the offending header.
	DeclaredLen int
	// DeclaredEnd is Start-of-header + HeaderSize + DeclaredLen when the
	// header declared a segment extent.
	DeclaredEnd int64
	// Message is a human-readable explanation.
	Message string
}

// Stats is a point-in-time counters snapshot.
type Stats struct {
	// BytesFed is the total number of bytes accepted by Write.
	BytesFed int64
	// Pages is the number of physical pages touched (ceil(BytesFed/PageSize)).
	Pages int64
	// Records is the number of complete records emitted.
	Records int64
	// Damages is the total number of damage events.
	Damages int64
	// ByKind counts damage events by kind. The returned map is a copy.
	ByKind map[DamageKind]int64
}

type parserState uint8

const (
	stateHeader parserState = iota
	statePayload
	statePad
	stateSkip
)

// zeroHeader is the all-zero 7-byte pattern used by physical-page padding.
var zeroHeader = [HeaderSize]byte{}

// Machine is the streaming reassembly state machine.
//
// A Machine is fed sequentially through Write (it implements io.Writer) with
// chunks of arbitrary size - one byte, 64 KiB blocks, network reads or
// anything in between. Chunk boundaries never affect the result. Complete
// records and damage events are delivered through the configured handlers
// synchronously inside Write (or Finish for end-of-stream truncation).
//
// The Machine keeps at most one assembly buffer of MaxRecordBytes and a
// fixed 7-byte header accumulator; it never buffers a whole page or the
// whole stream. It is not safe for concurrent use.
type Machine struct {
	cfg Config

	// pos is the absolute offset of the byte currently being processed;
	// Write increments it after each step.
	pos int64

	state parserState

	// 7-byte header reassembly, tolerant of splits across Write calls.
	header   [HeaderSize]byte
	headerN  int
	hdrStart int64

	// Per-segment incremental CRC state and payload framing.
	crc          uint32
	wantChecksum uint32
	payLeft      int
	paySegStart  int64
	segType      SegmentType
	oneByte      [1]byte

	// Open logical-record assembly. recBuf has capacity MaxRecordBytes and
	// is released (set to nil) as soon as the record is emitted or aborted.
	recBuf   []byte
	recStart int64
	recSegs  int
	recOpen  bool

	// Recovery: bytes with pos < skipUntil are discarded; skipUntil is a
	// physical page start.
	skipUntil int64

	recordCount uint64
	damageCount int64
	byKind      map[DamageKind]int64

	onRecord func(Record)
	onDamage func(Damage)

	finished bool
}

// New creates a Machine with the given options. Invalid/out-of-range option
// values are normalized to the safe bounds rather than reported.
func New(opts ...Option) *Machine {
	cfg := DefaultConfig()
	for _, opt := range opts {
		if opt != nil {
			opt(&cfg)
		}
	}
	return newMachine(normalizeConfig(cfg))
}

// NewWithConfig creates a Machine from an explicit Config and returns an
// error when the configuration violates the page/resource constraints.
func NewWithConfig(cfg Config) (*Machine, error) {
	if err := validateConfig(cfg); err != nil {
		return nil, err
	}
	return newMachine(cfg), nil
}

func newMachine(cfg Config) *Machine {
	return &Machine{
		cfg:    cfg,
		state:  stateHeader,
		byKind: make(map[DamageKind]int64),
	}
}

// SetRecordHandler registers the callback invoked for every complete record.
// It must be set before feeding; the callback runs synchronously from Write.
func (m *Machine) SetRecordHandler(handler func(Record)) { m.onRecord = handler }

// SetDamageHandler registers the callback invoked for every damage event,
// including the exact damaged range and the resync interval.
func (m *Machine) SetDamageHandler(handler func(Damage)) { m.onDamage = handler }

// Write feeds p into the state machine. It always consumes all of p while the
// machine is active: stream corruption is reported as Damage events rather
// than as a Write error, because recovery continues page by page.
func (m *Machine) Write(p []byte) (int, error) {
	if m.finished {
		return 0, ErrFinished
	}
	for _, b := range p {
		m.step(b)
		m.pos++
	}
	return len(p), nil
}

// Stats returns a snapshot of the counters.
func (m *Machine) Stats() Stats {
	kinds := make(map[DamageKind]int64, len(m.byKind))
	for kind, count := range m.byKind {
		kinds[kind] = count
	}
	pages := int64(0)
	if m.pos > 0 {
		pages = (m.pos + int64(m.cfg.PageSize) - 1) / int64(m.cfg.PageSize)
	}
	return Stats{
		BytesFed: m.pos,
		Pages:    pages,
		Records:  int64(m.recordCount),
		Damages:  m.damageCount,
		ByKind:   kinds,
	}
}

// Finish signals end of stream. It reports a truncated open record or a
// partial header as a final damage event, then returns the counters. It is
// safe to call once; repeated calls return the current stats.
func (m *Machine) Finish() Stats {
	if m.finished {
		return m.Stats()
	}
	m.finished = true
	pageSize := int64(m.cfg.PageSize)

	switch {
	case m.state == stateSkip:
		// The fault that entered skip mode was already reported; if the
		// stream ends inside the discarded page there is nothing else to
		// align to.
	case m.recOpen:
		m.raiseDamage(Damage{
			Kind:    DamageTruncated,
			Page:    m.pos / pageSize,
			Offset:  m.pos,
			Start:   m.recStart,
			End:     m.pos,
			Segment: m.segType,
			Message: "stream ended before the terminal segment of an open record",
		})
		m.clearAssembly()
		m.state = stateHeader
		m.headerN = 0
	case m.state == stateHeader && m.headerN > 0:
		m.raiseDamage(Damage{
			Kind:    DamageTruncatedHeader,
			Page:    m.pos / pageSize,
			Offset:  m.pos,
			Start:   m.hdrStart,
			End:     m.pos,
			Message: "stream ended in the middle of a 7-byte segment header",
		})
		m.headerN = 0
	case m.state == statePayload:
		// Payload reception always belongs to an open record; kept as a
		// defensive fallback.
		m.raiseDamage(Damage{
			Kind:    DamageTruncated,
			Page:    m.pos / pageSize,
			Offset:  m.pos,
			Start:   m.paySegStart,
			End:     m.pos,
			Segment: m.segType,
			Message: "stream ended in the middle of a segment payload",
		})
		m.clearAssembly()
		m.state = stateHeader
	}
	return m.Stats()
}

// Close implements io.Closer by finishing the stream.
func (m *Machine) Close() error {
	m.Finish()
	return nil
}

// step processes one byte. m.pos is the absolute offset of this byte.
func (m *Machine) step(b byte) {
	// A skip interval ends exactly at a physical page start; the byte at
	// that offset is the first byte to parse after realignment.
	if m.state == stateSkip && m.pos >= m.skipUntil {
		m.state = stateHeader
		m.headerN = 0
	}

	switch m.state {
	case stateHeader:
		m.stepHeader(b)
	case statePayload:
		m.stepPayload(b)
	case statePad:
		m.stepPad(b)
	case stateSkip:
		// m.pos < m.skipUntil: discard the byte.
	}
}

func (m *Machine) stepHeader(b byte) {
	pageSize := int64(m.cfg.PageSize)
	if m.headerN == 0 {
		pageOffset := m.pos % pageSize
		// A header must be fully contained in the page. Fewer than 7 bytes
		// remain: this is the all-zero page tail.
		if pageSize-pageOffset < HeaderSize {
			m.state = statePad
			m.stepPad(b)
			return
		}
		m.hdrStart = m.pos
	}

	m.header[m.headerN] = b
	m.headerN++
	if m.headerN == HeaderSize {
		m.completeHeader()
	}
}

func (m *Machine) stepPad(_ byte) {
	// The page tail is defined as all-zero filler. It is consumed
	// transparently until the page end so that parsing resumes at the next
	// physical page boundary; content inside the filler never masks a fault
	// that was reachable through the segment framing.
	pageSize := int64(m.cfg.PageSize)
	pageOffset := m.pos % pageSize
	if pageOffset == pageSize-1 {
		// Last byte of the page consumed; the next byte starts a fresh page.
		m.headerN = 0
		m.state = stateHeader
	}
}

func (m *Machine) completeHeader() {
	header := ParseHeader(m.header[:])
	pageSize := int64(m.cfg.PageSize)
	headerStart := m.hdrStart
	pageIndex := headerStart / pageSize
	pageEnd := (pageIndex + 1) * pageSize
	headerEnd := headerStart + HeaderSize
	segmentEnd := headerEnd + int64(header.Length)
	cursor := headerEnd // exclusive cursor after the 7 header bytes

	// An all-zero 7-byte candidate is the physical-page zero-fill tail
	// (the defined padding content), not a segment header: every real type
	// byte is non-zero. Consume the rest of the page as padding and align at
	// the next page start.
	if m.header == zeroHeader {
		m.headerN = 0
		if headerEnd == pageEnd {
			m.state = stateHeader
		} else {
			m.state = statePad
		}
		return
	}

	if !header.Type.Valid() {
		m.reportHeaderFault(DamageBadHeader, header, headerStart, headerEnd,
			pageIndex, cursor, pageEnd, "unknown segment type")
		return
	}

	if int(header.Length) > m.cfg.MaxFragmentPayload {
		end := segmentEnd
		if end > pageEnd {
			end = pageEnd
		}
		m.reportHeaderFault(DamageFragmentTooLarge, header, headerStart, end,
			pageIndex, cursor, pageEnd, "payload length exceeds the configured fragment cap")
		return
	}

	if segmentEnd > pageEnd {
		damage := Damage{
			Kind:        DamageLengthOutOfPage,
			Page:        pageIndex,
			Offset:      cursor,
			Start:       headerStart,
			End:         pageEnd,
			SkipStart:   cursor,
			SkipEnd:     pageEnd,
			Segment:     header.Type,
			DeclaredLen: int(header.Length),
			DeclaredEnd: segmentEnd,
			Message:     "segment header plus payload crosses the current physical page boundary",
		}
		m.raiseDamage(damage)
		m.skipToNextPage(headerStart)
		return
	}

	// Sequence validation against the open record.
	opensRecord := false
	switch header.Type {
	case SegmentSingle, SegmentFirst:
		if m.recOpen {
			m.reportSequenceBreak(header, headerStart, cursor, pageIndex, pageEnd)
			return
		}
		opensRecord = true
	case SegmentMiddle, SegmentLast:
		if !m.recOpen {
			kind := DamageOrphanMiddle
			message := "middle segment encountered without a preceding first segment"
			if header.Type == SegmentLast {
				kind = DamageOrphanTail
				message = "tail segment encountered without a preceding first segment"
			}
			m.raiseDamage(Damage{
				Kind:        kind,
				Page:        pageIndex,
				Offset:      cursor,
				Start:       headerStart,
				End:         segmentEnd,
				SkipStart:   cursor,
				SkipEnd:     pageEnd,
				Segment:     header.Type,
				DeclaredLen: int(header.Length),
				DeclaredEnd: segmentEnd,
				Message:     message,
			})
			m.skipToNextPage(headerStart)
			return
		}
	}

	// Hard assembly quota projection before touching the payload.
	assembled := 0
	if m.recOpen {
		assembled = len(m.recBuf)
	}
	if int64(assembled)+int64(header.Length) > int64(m.cfg.MaxRecordBytes) {
		rangeStart := m.recStart
		if opensRecord {
			rangeStart = headerStart
		}
		m.raiseDamage(Damage{
			Kind:        DamageRecordTooLarge,
			Page:        pageIndex,
			Offset:      cursor,
			Start:       rangeStart,
			End:         headerEnd,
			SkipStart:   cursor,
			SkipEnd:     pageEnd,
			Segment:     header.Type,
			DeclaredLen: int(header.Length),
			DeclaredEnd: segmentEnd,
			Message:     "assembled logical record would exceed the configured 128 KiB quota",
		})
		m.skipToNextPage(headerStart)
		return
	}

	if opensRecord {
		m.openRecord(headerStart)
	}
	m.beginPayload(header)
}

func (m *Machine) reportHeaderFault(kind DamageKind, header Header, start, end, page, offset, pageEnd int64, message string) {
	m.raiseDamage(Damage{
		Kind:        kind,
		Page:        page,
		Offset:      offset,
		Start:       start,
		End:         end,
		SkipStart:   offset,
		SkipEnd:     pageEnd,
		Segment:     header.Type,
		DeclaredLen: int(header.Length),
		DeclaredEnd: start + HeaderSize + int64(header.Length),
		Message:     message,
	})
	m.skipToNextPage(start)
}

func (m *Machine) reportSequenceBreak(header Header, offendingStart, offset, page, pageEnd int64) {
	m.raiseDamage(Damage{
		Kind:        DamageSequence,
		Page:        page,
		Offset:      offset,
		Start:       m.recStart,
		End:         offendingStart,
		SkipStart:   offset,
		SkipEnd:     pageEnd,
		Segment:     header.Type,
		DeclaredLen: int(header.Length),
		DeclaredEnd: offendingStart + HeaderSize + int64(header.Length),
		Message:     "segment sequence interrupted: a new start segment arrived while a record was still open",
	})
	m.skipToNextPage(offendingStart)
}

func (m *Machine) openRecord(start int64) {
	m.recOpen = true
	m.recStart = start
	m.recSegs = 0
	// Exact-capacity allocation: append never reallocates past the quota and
	// the buffer is released when the record completes or is aborted.
	m.recBuf = make([]byte, 0, m.cfg.MaxRecordBytes)
}

func (m *Machine) beginPayload(header Header) {
	m.segType = header.Type
	m.payLeft = int(header.Length)
	m.paySegStart = m.hdrStart
	m.wantChecksum = header.Checksum
	// The checksum covers the raw length/type header bytes followed by the
	// payload; seed the rolling CRC with header[4:7].
	m.crc = crc32Update(0, m.header[4:7])
	m.state = statePayload
	if m.payLeft == 0 {
		m.completeSegment()
	}
}

func (m *Machine) stepPayload(b byte) {
	m.oneByte[0] = b
	m.crc = crc32Update(m.crc, m.oneByte[:])

	if m.recOpen {
		if len(m.recBuf) >= m.cfg.MaxRecordBytes {
			// Defense in depth: the header projection already bounds total
			// size, so this only triggers on a configuration inconsistency.
			pageSize := int64(m.cfg.PageSize)
			target := (m.pos/pageSize + 1) * pageSize
			m.raiseDamage(Damage{
				Kind:      DamageRecordTooLarge,
				Page:      m.pos / pageSize,
				Offset:    m.pos + 1,
				Start:     m.recStart,
				End:       m.pos + 1,
				SkipStart: m.pos + 1,
				SkipEnd:   target,
				Segment:   m.segType,
				Message:   "record assembly reached the hard quota",
			})
			m.skipToNextPage(m.pos)
			return
		}
		m.recBuf = append(m.recBuf, b)
	}

	m.payLeft--
	if m.payLeft == 0 {
		m.completeSegment()
	}
}

func (m *Machine) completeSegment() {
	segmentEnd := m.pos + 1
	pageSize := int64(m.cfg.PageSize)

	if m.crc^m.cfg.ChecksumMask != m.wantChecksum {
		m.raiseDamage(Damage{
			Kind:      DamageChecksum,
			Page:      m.paySegStart / pageSize,
			Offset:    segmentEnd,
			Start:     m.recStart,
			End:       segmentEnd,
			SkipStart: segmentEnd,
			SkipEnd:   (m.paySegStart/pageSize + 1) * pageSize,
			Segment:   m.segType,
			Message:   "segment masked checksum mismatch",
		})
		m.skipToNextPage(m.paySegStart)
		return
	}

	m.recSegs++
	if m.segType == SegmentSingle || m.segType == SegmentLast {
		record := Record{
			Index:    m.recordCount + 1,
			Data:     m.recBuf,
			Start:    m.recStart,
			End:      segmentEnd,
			Segments: m.recSegs,
		}
		m.recordCount++
		if m.onRecord != nil {
			m.onRecord(record)
		}
		m.clearAssembly()
	}

	m.headerN = 0
	m.state = stateHeader
}

// skipToNextPage discards bytes until the next physical page start after ref
// and resets all per-record framing state.
func (m *Machine) skipToNextPage(ref int64) {
	pageSize := int64(m.cfg.PageSize)
	m.skipUntil = (ref/pageSize + 1) * pageSize
	m.state = stateSkip
	m.headerN = 0
	m.clearAssembly()
}

func (m *Machine) clearAssembly() {
	m.recOpen = false
	m.recBuf = nil
	m.recSegs = 0
	m.crc = 0
	m.wantChecksum = 0
	m.payLeft = 0
	m.paySegStart = 0
	m.segType = 0
}

func (m *Machine) raiseDamage(damage Damage) {
	m.damageCount++
	if m.byKind == nil {
		m.byKind = make(map[DamageKind]int64)
	}
	m.byKind[damage.Kind]++
	if m.onDamage != nil {
		m.onDamage(damage)
	}
}
