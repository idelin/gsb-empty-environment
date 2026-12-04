package rtp

import (
	"encoding/binary"
	"errors"
	"fmt"
)

// RTCP packet types (RFC 3550 section 6.2 and RFC 4585).
const (
	RTCPTypeSR    uint8 = 200 // Sender Report
	RTCPTypeRR    uint8 = 201 // Receiver Report
	RTCPTypeSDES  uint8 = 202 // Source Description
	RTCPTypeBYE   uint8 = 203 // Goodbye
	RTCPTypeAPP   uint8 = 204 // Application-defined
	RTCPTypeRTPFB uint8 = 205 // Transport-layer feedback (RFC 4585)
	RTCPTypePSFB  uint8 = 206 // Payload-specific feedback (RFC 4585)
)

// SDES item types (RFC 3550 section 6.5).
const (
	SDESItemEND   uint8 = 0
	SDESItemCNAME uint8 = 1
	SDESItemNAME  uint8 = 2
	SDESItemEMAIL uint8 = 3
	SDESItemPHONE uint8 = 4
	SDESItemLOC   uint8 = 5
	SDESItemTOOL  uint8 = 6
	SDESItemNOTE  uint8 = 7
	SDESItemPRIV  uint8 = 8
)

const rtcpHeaderLen = 4

// RTCP errors.
var (
	ErrShortRTCP      = errors.New("rtp: RTCP packet shorter than common header")
	ErrBadRTCPVersion = errors.New("rtp: unsupported RTCP version (want 2)")
	ErrBadRTCPLength  = errors.New("rtp: RTCP length field inconsistent with buffer")
	ErrBadRTCPBody    = errors.New("rtp: malformed RTCP body")
	ErrRTCPTooLarge   = errors.New("rtp: RTCP packet exceeds 65535 words")
)

// RTCPPacket is implemented by every concrete RTCP message.
type RTCPPacket interface {
	// RTCPType returns the RTCP packet type (PT field).
	RTCPType() uint8
	// Marshal serializes the message including its common header.
	Marshal() ([]byte, error)
}

// RTCPHeader is the 4-byte common RTCP header (RFC 3550 section 6.1).
type RTCPHeader struct {
	Version uint8
	Padding bool
	// Count is the reception-report count (RC) for SR/RR, the source
	// count (SC) for SDES/BYE, or the feedback message type (FMT) for
	// RTPFB/PSFB.
	Count  uint8
	Type   uint8
	Length uint16 // length field: total size in 32-bit words minus one
}

// Size returns the total packet size in bytes implied by the length field.
func (h RTCPHeader) Size() int { return 4 * (int(h.Length) + 1) }

// CompoundPacket is an RFC 3550 compound RTCP packet: a concatenation of
// one or more RTCP messages.
type CompoundPacket struct {
	Packets []RTCPPacket
}

// RTCPType implements RTCPPacket for a compound (returns the first type).
func (c *CompoundPacket) RTCPType() uint8 {
	if len(c.Packets) > 0 {
		return c.Packets[0].RTCPType()
	}
	return 0
}

// Marshal concatenates the marshaled messages.
func (c *CompoundPacket) Marshal() ([]byte, error) {
	var out []byte
	for _, pkt := range c.Packets {
		b, err := pkt.Marshal()
		if err != nil {
			return nil, err
		}
		out = append(out, b...)
	}
	return out, nil
}

// ParseCompound strictly parses a compound RTCP packet into its messages.
// Unknown message types are retained as *UnknownRTCP so that a compound
// containing e.g. PSFB does not fail the whole parse.
func ParseCompound(data []byte) (*CompoundPacket, error) {
	if len(data) == 0 {
		return nil, ErrShortRTCP
	}
	c := &CompoundPacket{}
	offset := 0
	for offset < len(data) {
		pkt, consumed, err := parseRTCPMessage(data[offset:])
		if err != nil {
			return nil, fmt.Errorf("rtp: compound offset %d: %w", offset, err)
		}
		c.Packets = append(c.Packets, pkt)
		offset += consumed
	}
	return c, nil
}

// ParseRTCP parses exactly one RTCP message. Trailing bytes are rejected.
func ParseRTCP(data []byte) (RTCPPacket, error) {
	pkt, consumed, err := parseRTCPMessage(data)
	if err != nil {
		return nil, err
	}
	if consumed != len(data) {
		return nil, fmt.Errorf("%w: %d trailing bytes after RTCP message", ErrBadRTCPLength, len(data)-consumed)
	}
	return pkt, nil
}

func parseRTCPMessage(data []byte) (RTCPPacket, int, error) {
	hdr, size, err := decodeRTCPHeader(data)
	if err != nil {
		return nil, 0, err
	}
	body := data[rtcpHeaderLen:size]
	if hdr.Padding {
		pad := int(data[size-1])
		if pad == 0 || pad > len(body) {
			return nil, 0, fmt.Errorf("%w: invalid padding %d", ErrBadPadding, pad)
		}
		body = body[:len(body)-pad]
	}

	var pkt RTCPPacket
	switch hdr.Type {
	case RTCPTypeSR:
		pkt, err = parseSenderReport(hdr, body)
	case RTCPTypeRR:
		pkt, err = parseReceiverReport(hdr, body)
	case RTCPTypeSDES:
		pkt, err = parseSDES(hdr, body)
	case RTCPTypeBYE:
		pkt, err = parseBye(hdr, body)
	case RTCPTypeRTPFB:
		pkt, err = parseRTPFeedback(hdr, body)
	case RTCPTypePSFB:
		pkt, err = parsePayloadFeedback(hdr, body)
	default:
		pkt = &UnknownRTCP{Header: hdr, Body: append([]byte(nil), body...)}
		err = nil
	}
	if err != nil {
		return nil, 0, err
	}
	return pkt, size, nil
}

func decodeRTCPHeader(b []byte) (RTCPHeader, int, error) {
	if len(b) < rtcpHeaderLen {
		return RTCPHeader{}, 0, ErrShortRTCP
	}
	if b[0]&0xc0 != RTPVersion<<6 {
		return RTCPHeader{}, 0, fmt.Errorf("%w: got version %d", ErrBadRTCPVersion, b[0]>>6)
	}
	h := RTCPHeader{
		Version: RTPVersion,
		Padding: b[0]&0x20 != 0,
		Count:   b[0] & 0x1f,
		Type:    b[1],
		Length:  binary.BigEndian.Uint16(b[2:4]),
	}
	size := h.Size()
	if size < rtcpHeaderLen || size > len(b) {
		return RTCPHeader{}, 0, fmt.Errorf("%w: length field %d -> size %d, buffer %d", ErrBadRTCPLength, h.Length, size, len(b))
	}
	return h, size, nil
}

// buildRTCP assembles an RTCP message. body is the type-specific payload
// (without common header and without padding). pad is the explicit padding
// size; when zero, enough zero padding is appended to make the packet a
// multiple of 32 bits. The final padding octet carries the pad count.
func buildRTCP(pt, count uint8, body []byte, pad int) ([]byte, error) {
	if count > 0x1f {
		return nil, fmt.Errorf("rtp: RTCP count/FMT %d exceeds 5 bits", count)
	}
	if pad == 0 {
		if rem := len(body) % 4; rem != 0 {
			pad = 4 - rem
		}
	}
	if pad < 0 || pad > 255 {
		return nil, fmt.Errorf("%w: padding size %d", ErrBadPadding, pad)
	}
	total := rtcpHeaderLen + len(body) + pad
	if total%4 != 0 {
		return nil, fmt.Errorf("%w: packet size %d not 32-bit aligned", ErrBadRTCPLength, total)
	}
	words := total/4 - 1
	if words > 0xffff {
		return nil, ErrRTCPTooLarge
	}
	out := make([]byte, total)
	out[0] = RTPVersion<<6 | count
	if pad > 0 {
		out[0] |= 0x20
	}
	out[1] = pt
	binary.BigEndian.PutUint16(out[2:4], uint16(words))
	copy(out[rtcpHeaderLen:], body)
	if pad > 0 {
		out[len(out)-1] = byte(pad)
	}
	return out, nil
}

// ReportBlock is one RFC 3550 section 6.4.1 reception report block.
// CumulativeLost is the signed 24-bit value held in the wire field; the
// encoder saturates it to [-8388608, 8388607].
type ReportBlock struct {
	SSRC             uint32
	FractionLost     uint8
	CumulativeLost   int32
	HighestSequence  uint32
	Jitter           uint32
	LastSR           uint32
	DelaySinceLastSR uint32
}

const reportBlockSize = 24

func (r ReportBlock) appendTo(b []byte) []byte {
	b = appendUint32(b, r.SSRC)
	b = append(b, r.FractionLost)
	lost := EncodeSigned24(r.CumulativeLost)
	b = append(b, lost[0], lost[1], lost[2])
	b = appendUint32(b, r.HighestSequence)
	b = appendUint32(b, r.Jitter)
	b = appendUint32(b, r.LastSR)
	b = appendUint32(b, r.DelaySinceLastSR)
	return b
}

func parseReportBlock(b []byte) (ReportBlock, error) {
	if len(b) < reportBlockSize {
		return ReportBlock{}, fmt.Errorf("%w: report block needs %d bytes, have %d", ErrBadRTCPBody, reportBlockSize, len(b))
	}
	return ReportBlock{
		SSRC:             binary.BigEndian.Uint32(b[0:4]),
		FractionLost:     b[4],
		CumulativeLost:   DecodeSigned24(b[5:8]),
		HighestSequence:  binary.BigEndian.Uint32(b[8:12]),
		Jitter:           binary.BigEndian.Uint32(b[12:16]),
		LastSR:           binary.BigEndian.Uint32(b[16:20]),
		DelaySinceLastSR: binary.BigEndian.Uint32(b[20:24]),
	}, nil
}

func appendReportBlocks(body []byte, blocks []ReportBlock) []byte {
	for _, rb := range blocks {
		body = rb.appendTo(body)
	}
	return body
}

func parseReportBlocks(b []byte, count int) ([]ReportBlock, error) {
	if len(b) < count*reportBlockSize {
		return nil, fmt.Errorf("%w: %d report blocks need %d bytes, have %d", ErrBadRTCPBody, count, count*reportBlockSize, len(b))
	}
	blocks := make([]ReportBlock, count)
	for i := 0; i < count; i++ {
		rb, err := parseReportBlock(b[i*reportBlockSize:])
		if err != nil {
			return nil, err
		}
		blocks[i] = rb
	}
	return blocks, nil
}

// SenderReport is an RTCP SR message (PT 200).
type SenderReport struct {
	SSRC         uint32
	NTPTimestamp uint64 // raw 64-bit NTP timestamp (16-bit seconds + 16-bit fraction layout as a uint64)
	RTPTimestamp uint32
	PacketCount  uint32
	OctetCount   uint32
	Reports      []ReportBlock
	PaddingSize  int
}

// RTCPType implements RTCPPacket.
func (s *SenderReport) RTCPType() uint8 { return RTCPTypeSR }

// Marshal serializes the SR.
func (s *SenderReport) Marshal() ([]byte, error) {
	if len(s.Reports) > MaxRTCPReportBlocks {
		return nil, fmt.Errorf("rtp: SR has %d report blocks, max %d", len(s.Reports), MaxRTCPReportBlocks)
	}
	body := make([]byte, 0, 24+reportBlockSize*len(s.Reports))
	body = appendUint32(body, s.SSRC)
	body = appendUint32(body, uint32(s.NTPTimestamp>>32))
	body = appendUint32(body, uint32(s.NTPTimestamp))
	body = appendUint32(body, s.RTPTimestamp)
	body = appendUint32(body, s.PacketCount)
	body = appendUint32(body, s.OctetCount)
	body = appendReportBlocks(body, s.Reports)
	return buildRTCP(RTCPTypeSR, uint8(len(s.Reports)), body, s.PaddingSize)
}

func parseSenderReport(h RTCPHeader, body []byte) (*SenderReport, error) {
	if len(body) < 24 {
		return nil, fmt.Errorf("%w: SR sender info needs 24 bytes, have %d", ErrBadRTCPBody, len(body))
	}
	sr := &SenderReport{
		SSRC:         binary.BigEndian.Uint32(body[0:4]),
		NTPTimestamp: uint64(binary.BigEndian.Uint32(body[4:8]))<<32 | uint64(binary.BigEndian.Uint32(body[8:12])),
		RTPTimestamp: binary.BigEndian.Uint32(body[12:16]),
		PacketCount:  binary.BigEndian.Uint32(body[16:20]),
		OctetCount:   binary.BigEndian.Uint32(body[20:24]),
	}
	blocks, err := parseReportBlocks(body[24:], int(h.Count))
	if err != nil {
		return nil, err
	}
	sr.Reports = blocks
	return sr, nil
}

// ReceiverReport is an RTCP RR message (PT 201).
type ReceiverReport struct {
	SSRC        uint32
	Reports     []ReportBlock
	PaddingSize int
}

// RTCPType implements RTCPPacket.
func (r *ReceiverReport) RTCPType() uint8 { return RTCPTypeRR }

// Marshal serializes the RR.
func (r *ReceiverReport) Marshal() ([]byte, error) {
	if len(r.Reports) > MaxRTCPReportBlocks {
		return nil, fmt.Errorf("rtp: RR has %d report blocks, max %d", len(r.Reports), MaxRTCPReportBlocks)
	}
	body := make([]byte, 0, 4+reportBlockSize*len(r.Reports))
	body = appendUint32(body, r.SSRC)
	body = appendReportBlocks(body, r.Reports)
	return buildRTCP(RTCPTypeRR, uint8(len(r.Reports)), body, r.PaddingSize)
}

func parseReceiverReport(h RTCPHeader, body []byte) (*ReceiverReport, error) {
	if len(body) < 4 {
		return nil, fmt.Errorf("%w: RR SSRC needs 4 bytes, have %d", ErrBadRTCPBody, len(body))
	}
	rr := &ReceiverReport{SSRC: binary.BigEndian.Uint32(body[0:4])}
	blocks, err := parseReportBlocks(body[4:], int(h.Count))
	if err != nil {
		return nil, err
	}
	rr.Reports = blocks
	return rr, nil
}

// MaxRTCPReportBlocks is the maximum number of report blocks in one SR/RR
// (the RC field is 5 bits).
const MaxRTCPReportBlocks = 31

// SDESItem is one source-description item.
type SDESItem struct {
	Type  uint8
	Value []byte
}

// CNAME returns the CNAME value when the item is a CNAME item.
func (i SDESItem) CNAME() string {
	if i.Type == SDESItemCNAME {
		return string(i.Value)
	}
	return ""
}

// SDESChunk is one SDES chunk: an SSRC followed by its items.
type SDESChunk struct {
	SSRC  uint32
	Items []SDESItem
}

// CNAME returns the CNAME of the chunk, or "".
func (c SDESChunk) CNAME() string {
	for _, item := range c.Items {
		if v := item.CNAME(); v != "" || item.Type == SDESItemCNAME {
			return string(item.Value)
		}
	}
	return ""
}

// NewCNAMEChunk builds an SDES chunk containing only a CNAME item.
func NewCNAMEChunk(ssrc uint32, cname string) SDESChunk {
	return SDESChunk{SSRC: ssrc, Items: []SDESItem{{Type: SDESItemCNAME, Value: []byte(cname)}}}
}

// SourceDescription is an RTCP SDES message (PT 202).
type SourceDescription struct {
	Chunks      []SDESChunk
	PaddingSize int
}

// RTCPType implements RTCPPacket.
func (s *SourceDescription) RTCPType() uint8 { return RTCPTypeSDES }

// Marshal serializes the SDES. Each chunk is padded to a 32-bit boundary with
// zero octets after its END item.
func (s *SourceDescription) Marshal() ([]byte, error) {
	if len(s.Chunks) > MaxSDESChunks {
		return nil, fmt.Errorf("rtp: SDES has %d chunks, max %d", len(s.Chunks), MaxSDESChunks)
	}
	var body []byte
	for _, chunk := range s.Chunks {
		chunkBytes := []byte{}
		chunkBytes = appendUint32(chunkBytes, chunk.SSRC)
		for _, item := range chunk.Items {
			if len(item.Value) > 255 {
				return nil, fmt.Errorf("rtp: SDES item type %d value length %d exceeds 255", item.Type, len(item.Value))
			}
			if item.Type == SDESItemEND {
				return nil, fmt.Errorf("rtp: SDES END item is generated automatically")
			}
			chunkBytes = append(chunkBytes, item.Type, byte(len(item.Value)))
			chunkBytes = append(chunkBytes, item.Value...)
		}
		chunkBytes = append(chunkBytes, SDESItemEND)
		for len(chunkBytes)%4 != 0 {
			chunkBytes = append(chunkBytes, 0)
		}
		body = append(body, chunkBytes...)
	}
	return buildRTCP(RTCPTypeSDES, uint8(len(s.Chunks)), body, s.PaddingSize)
}

// MaxSDESChunks is the maximum number of SDES chunks (SC is 5 bits).
const MaxSDESChunks = 31

func parseSDES(h RTCPHeader, body []byte) (*SourceDescription, error) {
	sdes := &SourceDescription{}
	offset := 0
	for chunkIndex := 0; chunkIndex < int(h.Count); chunkIndex++ {
		if offset+4 > len(body) {
			return nil, fmt.Errorf("%w: SDES chunk %d SSRC truncated", ErrBadRTCPBody, chunkIndex)
		}
		chunkStart := offset
		chunk := SDESChunk{SSRC: binary.BigEndian.Uint32(body[offset : offset+4])}
		offset += 4
		for {
			if offset >= len(body) {
				return nil, fmt.Errorf("%w: SDES chunk %d missing END", ErrBadRTCPBody, chunkIndex)
			}
			itemType := body[offset]
			offset++
			if itemType == SDESItemEND {
				break
			}
			if offset >= len(body) {
				return nil, fmt.Errorf("%w: SDES chunk %d item length truncated", ErrBadRTCPBody, chunkIndex)
			}
			itemLen := int(body[offset])
			offset++
			if offset+itemLen > len(body) {
				return nil, fmt.Errorf("%w: SDES chunk %d item value truncated", ErrBadRTCPBody, chunkIndex)
			}
			chunk.Items = append(chunk.Items, SDESItem{Type: itemType, Value: body[offset : offset+itemLen]})
			offset += itemLen
		}
		// Skip chunk padding to the next 32-bit boundary.
		aligned := chunkStart + ((offset - chunkStart + 3) &^ 3)
		if aligned > len(body) {
			return nil, fmt.Errorf("%w: SDES chunk %d padding overruns body", ErrBadRTCPBody, chunkIndex)
		}
		offset = aligned
		sdes.Chunks = append(sdes.Chunks, chunk)
	}
	if offset != len(body) {
		return nil, fmt.Errorf("%w: %d trailing bytes after %d SDES chunks", ErrBadRTCPBody, len(body)-offset, h.Count)
	}
	return sdes, nil
}

// Bye is an RTCP BYE message (PT 203).
type Bye struct {
	SSRCs       []uint32
	Reason      string
	PaddingSize int
}

// RTCPType implements RTCPPacket.
func (b *Bye) RTCPType() uint8 { return RTCPTypeBYE }

// Marshal serializes the BYE.
func (b *Bye) Marshal() ([]byte, error) {
	if len(b.SSRCs) > MaxByeSSRCs {
		return nil, fmt.Errorf("rtp: BYE has %d SSRCs, max %d", len(b.SSRCs), MaxByeSSRCs)
	}
	if len(b.Reason) > 255 {
		return nil, fmt.Errorf("rtp: BYE reason length %d exceeds 255", len(b.Reason))
	}
	body := make([]byte, 0, 4*len(b.SSRCs)+1+len(b.Reason))
	for _, ssrc := range b.SSRCs {
		body = appendUint32(body, ssrc)
	}
	if b.Reason != "" {
		body = append(body, byte(len(b.Reason)))
		body = append(body, b.Reason...)
	}
	return buildRTCP(RTCPTypeBYE, uint8(len(b.SSRCs)), body, b.PaddingSize)
}

// MaxByeSSRCs is the maximum number of SSRCs in a BYE (SC is 5 bits).
const MaxByeSSRCs = 31

func parseBye(h RTCPHeader, body []byte) (*Bye, error) {
	bye := &Bye{}
	ssrcCount := int(h.Count)
	if len(body) < 4*ssrcCount {
		return nil, fmt.Errorf("%w: BYE SSRC list needs %d bytes, have %d", ErrBadRTCPBody, 4*ssrcCount, len(body))
	}
	for i := 0; i < ssrcCount; i++ {
		bye.SSRCs = append(bye.SSRCs, binary.BigEndian.Uint32(body[4*i:4*i+4]))
	}
	offset := 4 * ssrcCount
	if offset < len(body) {
		reasonLen := int(body[offset])
		offset++
		if offset+reasonLen > len(body) {
			return nil, fmt.Errorf("%w: BYE reason truncated", ErrBadRTCPBody)
		}
		bye.Reason = string(body[offset : offset+reasonLen])
		offset += reasonLen
	}
	if offset != len(body) {
		return nil, fmt.Errorf("%w: %d trailing bytes after BYE reason", ErrBadRTCPBody, len(body)-offset)
	}
	return bye, nil
}

// UnknownRTCP retains an unrecognized RTCP message type verbatim.
type UnknownRTCP struct {
	Header RTCPHeader
	Body   []byte
}

// RTCPType implements RTCPPacket.
func (u *UnknownRTCP) RTCPType() uint8 { return u.Header.Type }

// Marshal re-serializes the retained message with its original header.
func (u *UnknownRTCP) Marshal() ([]byte, error) {
	// The parser stripped any padding; buildRTCP re-aligns the body.
	return buildRTCP(u.Header.Type, u.Header.Count, u.Body, 0)
}
