package rsocket

import (
	"encoding/binary"
	"sync"
)

// Reassembler reassembles fragmented RSocket frames independently per stream.
// Fragments belonging to different streams may arrive interleaved. A Joiner is
// created when a frame carrying FOLLOWS arrives and deleted as soon as that
// single logical frame is complete (FOLLOWS cleared), so independent logical
// frames on the same stream never share accumulator state.
type Reassembler struct {
	mu      sync.Mutex
	joiners map[uint32]*Joiner
}

// NewReassembler creates an empty Reassembler.
func NewReassembler() *Reassembler {
	return &Reassembler{joiners: make(map[uint32]*Joiner)}
}

// Active returns the number of streams currently holding reassembly state.
func (r *Reassembler) Active() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return len(r.joiners)
}

// Has reports whether reassembly state exists for a stream.
func (r *Reassembler) Has(streamID uint32) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	_, ok := r.joiners[streamID]
	return ok
}

// Delete discards any reassembly state for a stream.
func (r *Reassembler) Delete(streamID uint32) {
	r.mu.Lock()
	defer r.mu.Unlock()
	delete(r.joiners, streamID)
}

// Reset removes all reassembly state.
func (r *Reassembler) Reset() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.joiners = make(map[uint32]*Joiner)
}

// Joiner accumulates fragments for one logical frame on one stream.
type Joiner struct {
	firstType FrameType
	streamID  uint32
	initialN  uint32
	complete  bool
	metaTotal int
	meta      []byte
	data      []byte
}

// Offer feeds one complete encoded wire frame into the reassembler. The
// returned frame is nil while fragments for a logical frame are still being
// accumulated.
func (r *Reassembler) Offer(wire []byte) (Frame, error) {
	if len(wire) < headerSize {
		return nil, ErrShortFrame
	}
	if wire[0]&0x80 != 0 {
		return nil, ErrReservedBitSet
	}
	h, err := decodeHeader(wire)
	if err != nil {
		return nil, err
	}

	switch h.Type {
	case TypeSetup, TypeLease, TypeRequestN, TypeCancel, TypeError:
		if h.Flags&FlagFollows != 0 {
			return nil, ErrReassembly
		}
	}

	// Terminal frames always release every piece of per stream state.
	if h.Type == TypeCancel || h.Type == TypeError {
		r.mu.Lock()
		delete(r.joiners, h.StreamID)
		r.mu.Unlock()
		f, _, derr := DecodeFrame(wire)
		return f, derr
	}

	if h.Type != TypeRequestResponse && h.Type != TypeRequestStream &&
		h.Type != TypeRequestChannel && h.Type != TypePayload {
		f, _, derr := DecodeFrame(wire)
		return f, derr
	}

	r.mu.Lock()
	defer r.mu.Unlock()

	j, active := r.joiners[h.StreamID]
	if active {
		if h.Type != TypePayload {
			delete(r.joiners, h.StreamID)
			return nil, ErrReassembly
		}
		if err := j.consume(wire); err != nil {
			delete(r.joiners, h.StreamID)
			return nil, err
		}
		if h.Flags&FlagComplete != 0 {
			j.complete = true
		}
		if h.HasFollows() {
			return nil, nil
		}
		out, err := j.build()
		delete(r.joiners, h.StreamID)
		if err != nil {
			return nil, err
		}
		return out, nil
	}

	if !h.HasFollows() {
		f, _, derr := DecodeFrame(wire)
		return f, derr
	}

	j = &Joiner{firstType: h.Type, streamID: h.StreamID}
	if err := j.consume(wire); err != nil {
		delete(r.joiners, h.StreamID)
		return nil, err
	}
	r.joiners[h.StreamID] = j
	return nil, nil
}

func (j *Joiner) consume(wire []byte) error {
	pos := headerSize
	h, _ := decodeHeader(wire)

	firstFragment := j.metaTotal == 0 && len(j.meta) == 0 && len(j.data) == 0
	if firstFragment && (j.firstType == TypeRequestStream || j.firstType == TypeRequestChannel) {
		if len(wire) < pos+4 {
			return ErrShortFrame
		}
		j.initialN = binary.BigEndian.Uint32(wire[pos:])
		pos += 4
	}
	if firstFragment && h.Flags&FlagMetadata != 0 {
		if len(wire) < pos+3 {
			return ErrShortFrame
		}
		j.metaTotal = int(uint32(wire[pos])<<16 | uint32(wire[pos+1])<<8 | uint32(wire[pos+2]))
		pos += 3
	}

	body := wire[pos:]
	if j.metaTotal > 0 && len(j.meta) < j.metaTotal {
		need := j.metaTotal - len(j.meta)
		take := len(body)
		if take > need {
			take = need
		}
		j.meta = append(j.meta, body[:take]...)
		body = body[take:]
		if h.Flags&FlagMetadata == 0 && len(j.meta) < j.metaTotal {
			return ErrReassembly
		}
	}
	j.data = append(j.data, body...)

	if !h.HasFollows() && len(j.meta) != j.metaTotal {
		return ErrReassembly
	}
	return nil
}

func (j *Joiner) build() (Frame, error) {
	if len(j.meta) != j.metaTotal {
		return nil, ErrReassembly
	}
	meta := append([]byte(nil), j.meta...)
	data := append([]byte(nil), j.data...)
	switch j.firstType {
	case TypeRequestResponse:
		return &RequestResponseFrame{StreamID: j.streamID, Metadata: meta, Data: data}, nil
	case TypeRequestStream:
		return &RequestStreamFrame{
			StreamID: j.streamID, InitialN: j.initialN, Metadata: meta, Data: data,
		}, nil
	case TypeRequestChannel:
		return &RequestChannelFrame{
			StreamID: j.streamID, InitialN: j.initialN, Complete: j.complete,
			Metadata: meta, Data: data,
		}, nil
	default:
		return &PayloadFrame{
			StreamID: j.streamID, Complete: j.complete, Metadata: meta, Data: data,
		}, nil
	}
}
