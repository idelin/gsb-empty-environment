package rsocket

import "fmt"

// minMTU is the smallest fragment size accepted by a Fragmenter.
const minMTU = 64

// Fragmenter splits logical RSocket request/payload messages into wire frames
// no larger than the configured MTU, setting FOLLOWS on every fragment except
// the final one.
type Fragmenter struct {
	mtu int
}

// NewFragmenter creates a Fragmenter with the given maximum wire frame size.
func NewFragmenter(mtu int) (*Fragmenter, error) {
	if mtu < minMTU {
		return nil, fmt.Errorf("%w: mtu=%d minimum=%d", ErrMTUTooSmall, mtu, minMTU)
	}
	return &Fragmenter{mtu: mtu}, nil
}

// MTU returns the configured maximum wire frame size.
func (f *Fragmenter) MTU() int { return f.mtu }

// Fragment splits a logical interaction frame into one or more encoded wire
// frames no larger than the configured MTU. Supported initiators are
// REQUEST_RESPONSE, REQUEST_STREAM, REQUEST_CHANNEL and PAYLOAD. The 24 bit
// metadata length prefix is only written on the first fragment; the METADATA
// flag remains set on continuation fragments while metadata bytes remain and
// FOLLOWS marks every fragment except the final one.
func (f *Fragmenter) Fragment(frame Frame) ([][]byte, error) {
	firstType := frame.frameType()
	switch firstType {
	case TypeRequestResponse, TypeRequestStream, TypeRequestChannel, TypePayload:
	default:
		return nil, fmt.Errorf("rsocket: frame type %d cannot be fragmented", firstType)
	}

	meta := append([]byte(nil), metaOf(frame)...)
	data := append([]byte(nil), dataOf(frame)...)
	totalMeta := len(meta)
	if totalMeta >= maxMetadataLen {
		return nil, ErrMetadataTooLarge
	}

	var fixed []byte
	complete := false
	switch v := frame.(type) {
	case *RequestStreamFrame:
		fixed = u32Bytes(v.InitialN)
	case *RequestChannelFrame:
		fixed = u32Bytes(v.InitialN)
		complete = v.Complete
	case *PayloadFrame:
		complete = v.Complete
	}

	var out [][]byte
	first := true
	for {
		typ := TypePayload
		if first {
			typ = firstType
		}

		bodyCap := f.mtu - headerSize
		prefix := 0
		if first {
			prefix = len(fixed)
			if totalMeta > 0 {
				prefix += 3
			}
		}
		avail := bodyCap - prefix
		mLen := minInt(len(meta), avail)
		avail -= mLen
		dLen := minInt(len(data), avail)

		remaining := len(meta) - mLen + len(data) - dLen
		follows := remaining > 0

		flags := uint16(0)
		if mLen > 0 || (first && totalMeta > 0) {
			flags |= FlagMetadata
		}
		if complete && !follows {
			flags |= FlagComplete
		}
		if follows {
			flags |= FlagFollows
		}

		wire := make([]byte, 0, f.mtu)
		wire = Header{StreamID: frame.streamID(), Type: typ, Flags: flags}.encode(wire)
		if first {
			wire = append(wire, fixed...)
			if totalMeta > 0 {
				wire = appendU24(wire, uint32(totalMeta))
			}
		}
		wire = append(wire, meta[:mLen]...)
		wire = append(wire, data[:dLen]...)
		out = append(out, wire)

		meta = meta[mLen:]
		data = data[dLen:]
		first = false
		if !follows {
			return out, nil
		}
	}
}

func metaOf(f Frame) []byte {
	switch v := f.(type) {
	case *RequestResponseFrame:
		return v.Metadata
	case *RequestStreamFrame:
		return v.Metadata
	case *RequestChannelFrame:
		return v.Metadata
	case *PayloadFrame:
		return v.Metadata
	}
	return nil
}

func dataOf(f Frame) []byte {
	switch v := f.(type) {
	case *RequestResponseFrame:
		return v.Data
	case *RequestStreamFrame:
		return v.Data
	case *RequestChannelFrame:
		return v.Data
	case *PayloadFrame:
		return v.Data
	}
	return nil
}

func u32Bytes(v uint32) []byte {
	b := make([]byte, 4)
	b[0] = byte(v >> 24)
	b[1] = byte(v >> 16)
	b[2] = byte(v >> 8)
	b[3] = byte(v)
	return b
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}
