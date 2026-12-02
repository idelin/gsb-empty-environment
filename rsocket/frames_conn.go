package rsocket

import "encoding/binary"

// SetupFrame is the RSocket SETUP frame (stream id 0).
type SetupFrame struct {
	Lease          bool
	Resume         bool
	VersionMajor   uint16
	VersionMinor   uint16
	ResumeToken    []byte
	KeepAliveMills uint32
	MaxLifetime    uint32
	MetadataMIME   string
	DataMIME       string
	Metadata       []byte
	Data           []byte
}

func (f *SetupFrame) frameType() FrameType { return TypeSetup }
func (f *SetupFrame) streamID() uint32     { return 0 }
func (f *SetupFrame) flags() uint16 {
	fl := uint16(0)
	if f.Lease {
		fl |= FlagLease
	}
	if f.Resume {
		fl |= FlagResume
	}
	if len(f.Metadata) > 0 {
		fl |= FlagMetadata
	}
	return fl
}

func (f *SetupFrame) encode(dst []byte) []byte {
	dst = Header{Type: TypeSetup, Flags: f.flags()}.encode(dst)
	dst = binary.BigEndian.AppendUint32(dst, uint32(f.VersionMajor)<<16|uint32(f.VersionMinor))
	if f.Resume {
		dst = binary.BigEndian.AppendUint16(dst, uint16(len(f.ResumeToken)))
		dst = append(dst, f.ResumeToken...)
	}
	dst = binary.BigEndian.AppendUint32(dst, f.KeepAliveMills)
	dst = binary.BigEndian.AppendUint32(dst, f.MaxLifetime)
	dst = append(dst, byte(len(f.MetadataMIME)))
	dst = append(dst, f.MetadataMIME...)
	dst = append(dst, byte(len(f.DataMIME)))
	dst = append(dst, f.DataMIME...)
	return encodePayloadBody(dst, f.Metadata, f.Data)
}

func decodeSetup(h Header, c *cursor) (Frame, Header, error) {
	if h.StreamID != 0 {
		return nil, h, ErrNonZeroStreamID
	}
	f := &SetupFrame{
		Lease:  h.Flags&FlagLease != 0,
		Resume: h.Flags&FlagResume != 0,
	}
	v, err := c.u32()
	if err != nil {
		return nil, h, err
	}
	f.VersionMajor = uint16(v >> 16)
	f.VersionMinor = uint16(v)
	if f.Resume {
		token, err := c.lengthPrefixed(2)
		if err != nil {
			return nil, h, err
		}
		f.ResumeToken = token
	}
	if f.KeepAliveMills, err = c.u32(); err != nil {
		return nil, h, err
	}
	if f.MaxLifetime, err = c.u32(); err != nil {
		return nil, h, err
	}
	mm, err := c.mime()
	if err != nil {
		return nil, h, err
	}
	f.MetadataMIME = mm
	dm, err := c.mime()
	if err != nil {
		return nil, h, err
	}
	f.DataMIME = dm
	meta, data, err := c.payload(h.HasMetadata())
	if err != nil {
		return nil, h, err
	}
	f.Metadata, f.Data = meta, data
	return f, h, c.remain()
}

// LeaseFrame is the RSocket LEASE frame (stream id 0).
type LeaseFrame struct {
	TTLMillis uint32
	Requests  uint32
	Metadata  []byte
}

func (f *LeaseFrame) frameType() FrameType { return TypeLease }
func (f *LeaseFrame) streamID() uint32     { return 0 }
func (f *LeaseFrame) flags() uint16        { return payloadFlag(f.Metadata) }

func (f *LeaseFrame) encode(dst []byte) []byte {
	dst = Header{Type: TypeLease, Flags: f.flags()}.encode(dst)
	dst = binary.BigEndian.AppendUint32(dst, f.TTLMillis)
	dst = binary.BigEndian.AppendUint32(dst, f.Requests)
	return append(dst, f.Metadata...)
}

func decodeLease(h Header, c *cursor) (Frame, Header, error) {
	if h.StreamID != 0 {
		return nil, h, ErrNonZeroStreamID
	}
	f := &LeaseFrame{}
	var err error
	if f.TTLMillis, err = c.u32(); err != nil {
		return nil, h, err
	}
	if f.Requests, err = c.u32(); err != nil {
		return nil, h, err
	}
	if h.HasMetadata() {
		f.Metadata = c.rest()
	}
	return f, h, c.remain()
}

// KeepaliveFrame is the RSocket KEEPALIVE frame (stream id 0).
type KeepaliveFrame struct {
	Respond bool
	LastRcv uint64
	Data    []byte
}

func (f *KeepaliveFrame) frameType() FrameType { return TypeKeepalive }
func (f *KeepaliveFrame) streamID() uint32     { return 0 }
func (f *KeepaliveFrame) flags() uint16 {
	if f.Respond {
		return FlagRespond
	}
	return 0
}

func (f *KeepaliveFrame) encode(dst []byte) []byte {
	dst = Header{Type: TypeKeepalive, Flags: f.flags()}.encode(dst)
	dst = binary.BigEndian.AppendUint64(dst, f.LastRcv)
	return append(dst, f.Data...)
}

func decodeKeepalive(h Header, c *cursor) (Frame, Header, error) {
	if h.StreamID != 0 {
		return nil, h, ErrNonZeroStreamID
	}
	f := &KeepaliveFrame{Respond: h.Flags&FlagRespond != 0}
	last, err := c.u64()
	if err != nil {
		return nil, h, err
	}
	f.LastRcv = last
	f.Data = c.rest()
	return f, h, nil
}
