package rtp

import (
	"encoding/binary"
	"fmt"
	"sort"
)

// RFC 4585 feedback message types.
const (
	// RTPFBFmtGenericNACK is the FMT value for Generic NACK (section 6.2.1).
	RTPFBFmtGenericNACK uint8 = 1
)

// NackEntry is one Generic NACK FCI entry: a 16-bit packet ID (PID) and a
// 16-bit bitmask (BLP). PID itself is reported lost; bit k of BLP
// (0 <= k < 16, LSB first) reports PID+k+1 modulo 2^16 as lost. Thus one
// entry describes at most 17 consecutive missing sequence numbers.
type NackEntry struct {
	PID uint16
	BLP uint16
}

// Sequences returns all sequence numbers represented by the entry: PID
// followed by PID+k+1 for every set BLP bit, in increasing bit order, with
// 16-bit wrap arithmetic.
func (e NackEntry) Sequences() []uint16 {
	out := make([]uint16, 0, 1+popcount16(e.BLP))
	out = append(out, e.PID)
	for k := 0; k < 16; k++ {
		if e.BLP&(1<<uint(k)) != 0 {
			out = append(out, e.PID+uint16(k+1))
		}
	}
	return out
}

// Has reports whether seq is represented by this entry (PID or a set BLP
// bit), using 16-bit modular distance from PID.
func (e NackEntry) Has(seq uint16) bool {
	delta := seq - e.PID
	if delta == 0 {
		return true
	}
	if delta >= 1 && delta <= 16 {
		return e.BLP&(1<<uint(delta-1)) != 0
	}
	return false
}

// Popcount returns the number of set bits in the BLP.
func (e NackEntry) Popcount() int { return popcount16(e.BLP) }

func popcount16(v uint16) int {
	v = v - ((v >> 1) & 0x5555)
	v = (v & 0x3333) + ((v >> 2) & 0x3333)
	return int((v & 0x0f0f) + (v >> 4 & 0x0f))
}

// EncodeNackEntry builds a PID/BLP entry covering pid and the given follower
// sequences. Each follower must be at modular offset 1..16 from pid.
// Followers at offset 0 are ignored (pid itself is implicit).
func EncodeNackEntry(pid uint16, followers []uint16) (NackEntry, error) {
	var blp uint16
	for _, seq := range followers {
		delta := seq - pid
		if delta == 0 {
			continue
		}
		if delta < 1 || delta > 16 {
			return NackEntry{}, fmt.Errorf("rtp: sequence %d is outside PID %d + 1..16 window (delta %d)", seq, pid, delta)
		}
		blp |= 1 << uint(delta-1)
	}
	return NackEntry{PID: pid, BLP: blp}, nil
}

// PackNackEntry is a convenience wrapper that treats seqs[0] as PID and the
// remaining sequences as followers. It fails if the set does not fit one
// 17-packet window.
func PackNackEntry(seqs []uint16) (NackEntry, bool) {
	if len(seqs) == 0 {
		return NackEntry{}, false
	}
	entry, err := EncodeNackEntry(seqs[0], seqs[1:])
	if err != nil {
		return NackEntry{}, false
	}
	return entry, true
}

// UnpackNackEntry is the inverse of PackNackEntry: it returns the sequence
// numbers covered by the entry.
func UnpackNackEntry(e NackEntry) []uint16 { return e.Sequences() }

// GroupNackEntries groups extended (32-bit) missing sequence numbers into
// compact PID/BLP FCI entries. The input is sorted internally. Each entry
// covers a window of at most 17 consecutive positions (PID plus offsets
// 1..16); a gap larger than 16 starts a new entry. The low 16 bits of each
// window start become PID, so crossing 65535 -> 0 is encoded correctly.
func GroupNackEntries(missing []uint32) []NackEntry {
	if len(missing) == 0 {
		return nil
	}
	sorted := append([]uint32(nil), missing...)
	sort.Slice(sorted, func(i, j int) bool { return sorted[i] < sorted[j] })
	entries := make([]NackEntry, 0, (len(missing)+16)/17)
	for _, group := range groupExtendedSequences(sorted) {
		pidExt := group[0]
		entry := NackEntry{PID: uint16(pidExt)}
		for _, seq := range group[1:] {
			delta := seq - pidExt
			if delta >= 1 && delta <= 16 {
				entry.BLP |= 1 << uint(delta-1)
			}
		}
		entries = append(entries, entry)
	}
	return entries
}

// GenericNack is an RFC 4585 Generic NACK RTPFB message (FMT=1, PT=205).
type GenericNack struct {
	SenderSSRC  uint32
	MediaSSRC   uint32
	Entries     []NackEntry
	PaddingSize int
}

// RTCPType implements RTCPPacket.
func (n *GenericNack) RTCPType() uint8 { return RTCPTypeRTPFB }

// FMT returns the feedback message type (Generic NACK = 1).
func (n *GenericNack) FMT() uint8 { return RTPFBFmtGenericNACK }

// Marshal serializes the Generic NACK message.
func (n *GenericNack) Marshal() ([]byte, error) {
	body := make([]byte, 8+4*len(n.Entries))
	binary.BigEndian.PutUint32(body[0:4], n.SenderSSRC)
	binary.BigEndian.PutUint32(body[4:8], n.MediaSSRC)
	for i, e := range n.Entries {
		binary.BigEndian.PutUint16(body[8+4*i:], e.PID)
		binary.BigEndian.PutUint16(body[8+4*i+2:], e.BLP)
	}
	return buildRTCP(RTCPTypeRTPFB, RTPFBFmtGenericNACK, body, n.PaddingSize)
}

// NackSequences returns every sequence number requested by all entries.
func (n *GenericNack) NackSequences() []uint16 {
	var out []uint16
	for _, e := range n.Entries {
		out = append(out, e.Sequences()...)
	}
	return out
}

// RTPFeedback is a generic RFC 4585 RTPFB message for FMT values other than
// Generic NACK; the FCI is retained as raw bytes.
type RTPFeedback struct {
	FMT         uint8
	SenderSSRC  uint32
	MediaSSRC   uint32
	FCI         []byte
	PaddingSize int
}

// RTCPType implements RTCPPacket.
func (f *RTPFeedback) RTCPType() uint8 { return RTCPTypeRTPFB }

// Marshal serializes the generic feedback message.
func (f *RTPFeedback) Marshal() ([]byte, error) {
	body := make([]byte, 8+len(f.FCI))
	binary.BigEndian.PutUint32(body[0:4], f.SenderSSRC)
	binary.BigEndian.PutUint32(body[4:8], f.MediaSSRC)
	copy(body[8:], f.FCI)
	return buildRTCP(RTCPTypeRTPFB, f.FMT, body, f.PaddingSize)
}

// PayloadFeedback is an RFC 4585 PSFB message (PT=206) retained raw.
type PayloadFeedback struct {
	FMT         uint8
	SenderSSRC  uint32
	MediaSSRC   uint32
	FCI         []byte
	PaddingSize int
}

// RTCPType implements RTCPPacket.
func (f *PayloadFeedback) RTCPType() uint8 { return RTCPTypePSFB }

// Marshal serializes the payload feedback message.
func (f *PayloadFeedback) Marshal() ([]byte, error) {
	body := make([]byte, 8+len(f.FCI))
	binary.BigEndian.PutUint32(body[0:4], f.SenderSSRC)
	binary.BigEndian.PutUint32(body[4:8], f.MediaSSRC)
	copy(body[8:], f.FCI)
	return buildRTCP(RTCPTypePSFB, f.FMT, body, f.PaddingSize)
}

func parseRTPFeedback(h RTCPHeader, body []byte) (RTCPPacket, error) {
	if len(body) < 8 {
		return nil, fmt.Errorf("%w: RTPFB common fields need 8 bytes, have %d", ErrBadRTCPBody, len(body))
	}
	sender := binary.BigEndian.Uint32(body[0:4])
	media := binary.BigEndian.Uint32(body[4:8])
	fci := body[8:]
	if len(fci)%4 != 0 {
		return nil, fmt.Errorf("%w: RTPFB FCI length %d is not 32-bit aligned", ErrBadRTCPBody, len(fci))
	}
	if h.Count == RTPFBFmtGenericNACK {
		if len(fci) == 0 {
			return &GenericNack{SenderSSRC: sender, MediaSSRC: media}, nil
		}
		if len(fci)%4 != 0 {
			return nil, fmt.Errorf("%w: NACK FCI entries must be 4 bytes each", ErrBadRTCPBody)
		}
		nack := &GenericNack{SenderSSRC: sender, MediaSSRC: media, Entries: make([]NackEntry, 0, len(fci)/4)}
		for off := 0; off < len(fci); off += 4 {
			nack.Entries = append(nack.Entries, NackEntry{
				PID: binary.BigEndian.Uint16(fci[off : off+2]),
				BLP: binary.BigEndian.Uint16(fci[off+2 : off+4]),
			})
		}
		return nack, nil
	}
	return &RTPFeedback{FMT: h.Count, SenderSSRC: sender, MediaSSRC: media, FCI: append([]byte(nil), fci...)}, nil
}

func parsePayloadFeedback(h RTCPHeader, body []byte) (RTCPPacket, error) {
	if len(body) < 8 {
		return nil, fmt.Errorf("%w: PSFB common fields need 8 bytes, have %d", ErrBadRTCPBody, len(body))
	}
	return &PayloadFeedback{
		FMT:        h.Count,
		SenderSSRC: binary.BigEndian.Uint32(body[0:4]),
		MediaSSRC:  binary.BigEndian.Uint32(body[4:8]),
		FCI:        append([]byte(nil), body[8:]...),
	}, nil
}
