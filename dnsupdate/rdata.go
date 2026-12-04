package dnsupdate

// canonicalRData rewrites name-bearing RDATA into uncompressed canonical
// form (embedded names are absolute, lower-case wire names). For record
// types without embedded names the raw bytes are validated and copied.
func canonicalRData(msg []byte, off, rdlen int, rtype uint16) ([]byte, error) {
	end := off + rdlen
	if end > len(msg) {
		return nil, ErrWire
	}
	raw := msg[off:end]
	out := make([]byte, 0, rdlen)
	var err error
	// Zero-length RDATA is valid in the Prerequisite and Update sections
	// (e.g. CLASS=ANY/TYPE=A existence forms); nothing to canonicalize.
	if rdlen == 0 {
		return out, nil
	}
	// resolveName decodes a name from the RDATA fragment at rel. Relative
	// label runs parse locally; compression pointers are message-absolute
	// and must be resolved against the full message buffer.
	resolveName := func(rel int) (string, int, error) {
		if rel >= len(raw) {
			return "", 0, ErrWire
		}
		if raw[rel]&0xc0 == 0xc0 {
			if rel+1 >= len(raw) {
				return "", 0, ErrWire
			}
			// Compression pointers are absolute within the full message.
			ptr := int(raw[rel]&0x3f)<<8 | int(raw[rel+1])
			name, _, err := unpackName(msg, ptr)
			if err != nil {
				return "", 0, err
			}
			return name, rel + 2, nil
		}
		return unpackName(raw, rel)
	}
	switch rtype {
	case TypeNS, TypeCNAME, TypePTR:
		var name string
		var p int
		if name, p, err = resolveName(0); err != nil {
			return nil, err
		}
		if p != rdlen {
			return nil, ErrWire
		}
		if out, err = encodeNameRaw(out, name); err != nil {
			return nil, err
		}
	case TypeSOA:
		var mname, rname string
		var p, q int
		if mname, p, err = resolveName(0); err != nil {
			return nil, err
		}
		if rname, q, err = resolveName(p); err != nil {
			return nil, err
		}
		if q+20 != rdlen {
			return nil, ErrWire
		}
		if out, err = encodeNameRaw(out, mname); err != nil {
			return nil, err
		}
		if out, err = encodeNameRaw(out, rname); err != nil {
			return nil, err
		}
		out = append(out, raw[q:]...)
	case TypeMX:
		if rdlen < 3 {
			return nil, ErrWire
		}
		var name string
		var p int
		if name, p, err = resolveName(2); err != nil {
			return nil, err
		}
		if p != rdlen {
			return nil, ErrWire
		}
		out = append(out, raw[0], raw[1])
		if out, err = encodeNameRaw(out, name); err != nil {
			return nil, err
		}
	case TypeSRV:
		if rdlen < 7 {
			return nil, ErrWire
		}
		var name string
		var p int
		if name, p, err = resolveName(6); err != nil {
			return nil, err
		}
		if p != rdlen {
			return nil, ErrWire
		}
		out = append(out, raw[:6]...)
		if out, err = encodeNameRaw(out, name); err != nil {
			return nil, err
		}
	case TypeA:
		if rdlen != 4 {
			return nil, ErrWire
		}
		out = append(out, raw...)
	case TypeAAAA:
		if rdlen != 16 {
			return nil, ErrWire
		}
		out = append(out, raw...)
	case TypeTXT:
		if err := validateCharacterStrings(raw); err != nil {
			return nil, err
		}
		out = append(out, raw...)
	default:
		out = append(out, raw...)
	}
	return out, nil
}

// validateCharacterStrings verifies that raw is a non-empty sequence of
// RFC 1035 character-strings (length-prefixed, each at most 255 octets).
func validateCharacterStrings(raw []byte) error {
	if len(raw) == 0 {
		return ErrWire
	}
	p := 0
	for p < len(raw) {
		l := int(raw[p])
		p++
		if p+l > len(raw) {
			return ErrWire
		}
		p += l
	}
	return nil
}
