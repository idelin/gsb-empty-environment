package dnsmsg

// maxUDPMessage is the largest size defined for DNS over UDP.
const maxUDPMessage = 65535

// Parse decodes a complete DNS wire message. All names and rdata are fully
// validated; malformed compression, overlong labels or names and truncated
// sections produce an error and never a partially usable message.
func Parse(msg []byte) (*Message, error) {
	if len(msg) < 12 {
		return nil, ErrShortMessage
	}

	m := &Message{}
	m.ID = uint16(msg[0])<<8 | uint16(msg[1])
	flags := uint16(msg[2])<<8 | uint16(msg[3])
	m.Response = flags&0x8000 != 0
	m.Opcode = uint8((flags >> 11) & 0x0F)
	m.Authoritative = flags&0x0400 != 0
	m.Truncated = flags&0x0200 != 0
	m.RecursionDesired = flags&0x0100 != 0
	m.RecursionAvailable = flags&0x0080 != 0
	m.Zero = flags&0x0040 != 0
	m.AuthenticatedData = flags&0x0020 != 0
	m.CheckingDisabled = flags&0x0010 != 0
	m.RCode = uint8(flags & 0x000F)

	qdcount := int(uint16(msg[4])<<8 | uint16(msg[5]))
	ancount := int(uint16(msg[6])<<8 | uint16(msg[7]))
	nscount := int(uint16(msg[8])<<8 | uint16(msg[9]))
	arcount := int(uint16(msg[10])<<8 | uint16(msg[11]))

	off := 12
	var err error

	m.Question = make([]Question, 0, qdcount)
	for i := 0; i < qdcount; i++ {
		q := Question{}
		if q.Name, off, err = parseName(msg, off); err != nil {
			return nil, err
		}
		if off+4 > len(msg) {
			return nil, ErrTruncated
		}
		q.Type = Type(uint16(msg[off])<<8 | uint16(msg[off+1]))
		q.Class = Class(uint16(msg[off+2])<<8 | uint16(msg[off+3]))
		off += 4
		m.Question = append(m.Question, q)
	}

	if m.Answer, off, err = parseRecords(msg, off, ancount); err != nil {
		return nil, err
	}
	if m.Authority, off, err = parseRecords(msg, off, nscount); err != nil {
		return nil, err
	}
	if m.Additional, off, err = parseRecords(msg, off, arcount); err != nil {
		return nil, err
	}

	return m, nil
}

func parseRecords(msg []byte, off int, count int) ([]Record, int, error) {
	records := make([]Record, 0, count)
	for i := 0; i < count; i++ {
		rec := Record{}
		var err error
		if rec.Name, off, err = parseName(msg, off); err != nil {
			return nil, off, err
		}
		if off+10 > len(msg) {
			return nil, off, ErrTruncated
		}
		rec.Type = Type(uint16(msg[off])<<8 | uint16(msg[off+1]))
		rec.Class = Class(uint16(msg[off+2])<<8 | uint16(msg[off+3]))
		rec.TTL = uint32(msg[off+4])<<24 | uint32(msg[off+5])<<16 |
			uint32(msg[off+6])<<8 | uint32(msg[off+7])
		rdlen := int(uint16(msg[off+8])<<8 | uint16(msg[off+9]))
		off += 10
		if off+rdlen > len(msg) {
			return nil, off, ErrTruncated
		}
		if rec.Data, err = parseRData(msg, off, rdlen, rec.Type); err != nil {
			return nil, off, err
		}
		off += rdlen
		records = append(records, rec)
	}
	return records, off, nil
}

// Pack serializes the message using name compression across all sections.
func (m *Message) Pack() ([]byte, error) {
	return m.pack(true)
}

// PackNoCompress serializes the message without emitting compression
// pointers, which is useful for tests and for transports that forbid them.
func (m *Message) PackNoCompress() ([]byte, error) {
	return m.pack(false)
}

func (m *Message) pack(compress bool) ([]byte, error) {
	w := newWireWriter(512)
	if !compress {
		w.noCompress = true
	}

	// Reserve the 12-octet header; counts are patched in after encoding.
	w.writeBytes(make([]byte, 12))

	for _, q := range m.Question {
		if err := w.writeName(q.Name); err != nil {
			return nil, err
		}
		w.writeUint16(uint16(q.Type))
		w.writeUint16(uint16(q.Class))
	}

	var err error
	if w, err = writeRecords(w, m.Answer); err != nil {
		return nil, err
	}
	if w, err = writeRecords(w, m.Authority); err != nil {
		return nil, err
	}
	if w, err = writeRecords(w, m.Additional); err != nil {
		return nil, err
	}

	if len(w.buf) > maxUDPMessage {
		return nil, ErrMessageTooLarge
	}

	var flags uint16
	if m.Response {
		flags |= 0x8000
	}
	flags |= uint16(m.Opcode&0x0F) << 11
	if m.Authoritative {
		flags |= 0x0400
	}
	if m.Truncated {
		flags |= 0x0200
	}
	if m.RecursionDesired {
		flags |= 0x0100
	}
	if m.RecursionAvailable {
		flags |= 0x0080
	}
	if m.Zero {
		flags |= 0x0040
	}
	if m.AuthenticatedData {
		flags |= 0x0020
	}
	if m.CheckingDisabled {
		flags |= 0x0010
	}
	flags |= uint16(m.RCode & 0x0F)

	b := w.buf
	b[0] = byte(m.ID >> 8)
	b[1] = byte(m.ID)
	b[2] = byte(flags >> 8)
	b[3] = byte(flags)
	putCount(b[4:6], len(m.Question))
	putCount(b[6:8], len(m.Answer))
	putCount(b[8:10], len(m.Authority))
	putCount(b[10:12], len(m.Additional))

	out := make([]byte, len(b))
	copy(out, b)
	return out, nil
}

func writeRecords(w *wireWriter, records []Record) (*wireWriter, error) {
	for _, rec := range records {
		if err := w.writeName(rec.Name); err != nil {
			return nil, err
		}
		w.writeUint16(uint16(rec.Type))
		w.writeUint16(uint16(rec.Class))
		w.writeUint32(rec.TTL)

		// Reserve RDLEN and encode rdata inline so every offset registered
		// in the compression table is an absolute message offset.
		lenOff := len(w.buf)
		w.writeUint16(0)
		rdataStart := len(w.buf)
		if err := rec.Data.pack(w); err != nil {
			return nil, err
		}
		rdlen := len(w.buf) - rdataStart
		if rdlen > 0xFFFF {
			return nil, ErrRDataLength
		}
		w.buf[lenOff] = byte(rdlen >> 8)
		w.buf[lenOff+1] = byte(rdlen)
	}
	return w, nil
}

func putCount(dst []byte, count int) {
	if count > 0xFFFF {
		count = 0xFFFF
	}
	dst[0] = byte(count >> 8)
	dst[1] = byte(count)
}

// PackRData encodes a single rdata value without name compression. It is
// intended for structural comparisons and tests.
func PackRData(r RData) ([]byte, error) {
	w := newWireWriter(32)
	w.noCompress = true
	w.compression = make(map[string]int)
	if err := r.pack(w); err != nil {
		return nil, err
	}
	out := make([]byte, len(w.buf))
	copy(out, w.buf)
	return out, nil
}
