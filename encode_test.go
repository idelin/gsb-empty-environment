package ldapguard

// Minimal BER encoder helpers used to construct wire-format fixtures.

func concat(parts ...[]byte) []byte {
	var out []byte
	for _, p := range parts {
		out = append(out, p...)
	}
	return out
}

func encLen(n int) []byte {
	if n < 0x80 {
		return []byte{byte(n)}
	}
	var tmp [4]byte
	i := len(tmp)
	for n > 0 {
		i--
		tmp[i] = byte(n)
		n >>= 8
	}
	return append([]byte{0x80 | byte(len(tmp)-i)}, tmp[i:]...)
}

func encTLV(class byte, constructed bool, tag int, val []byte) []byte {
	id := class << 6
	if constructed {
		id |= 0x20
	}
	id |= byte(tag)
	out := []byte{id}
	out = append(out, encLen(len(val))...)
	return append(out, val...)
}

func encSeq(parts ...[]byte) []byte {
	return encTLV(ClassUniversal, true, tagSequence, concat(parts...))
}

func encApp(tag int, parts ...[]byte) []byte {
	return encTLV(ClassApplication, true, tag, concat(parts...))
}

func encCtx(tag int, constructed bool, val []byte) []byte {
	return encTLV(ClassContext, constructed, tag, val)
}

func encIntContent(n int64) []byte {
	var b [8]byte
	u := uint64(n)
	for i := 7; i >= 0; i-- {
		b[i] = byte(u)
		u >>= 8
	}
	start := 0
	for start < 7 {
		if b[start] == 0x00 && b[start+1]&0x80 == 0 {
			start++
		} else if b[start] == 0xff && b[start+1]&0x80 != 0 {
			start++
		} else {
			break
		}
	}
	return b[start:]
}

func encInt(n int64) []byte {
	return encTLV(ClassUniversal, false, tagInteger, encIntContent(n))
}

func encEnum(n int64) []byte {
	return encTLV(ClassUniversal, false, tagEnumerated, encIntContent(n))
}

func encOctet(s string) []byte {
	return encTLV(ClassUniversal, false, tagOctetString, []byte(s))
}

func encBool(b bool) []byte {
	v := byte(0x00)
	if b {
		v = 0xff
	}
	return encTLV(ClassUniversal, false, tagBoolean, []byte{v})
}

// buildBindMessage assembles a complete LDAPMessage carrying a BindRequest.
func buildBindMessage(msgID, version int64, name string, auth []byte) []byte {
	return encSeq(encInt(msgID), encApp(0, encInt(version), encOctet(name), auth))
}

func simpleAuth(password string) []byte {
	return encCtx(0, false, []byte(password))
}

func saslAuth(mechanism string, credentials []byte) []byte {
	parts := [][]byte{encOctet(mechanism)}
	if credentials != nil {
		parts = append(parts, encTLV(ClassUniversal, false, tagOctetString, credentials))
	}
	return encCtx(3, true, concat(parts...))
}

// buildSearchMessage assembles a complete LDAPMessage carrying a
// SearchRequest with a whole-subtree scope.
func buildSearchMessage(base string, filter []byte, attrs ...string) []byte {
	var sel [][]byte
	for _, a := range attrs {
		sel = append(sel, encOctet(a))
	}
	return encSeq(
		encInt(2),
		encApp(3,
			encOctet(base),
			encEnum(ScopeWholeSubtree),
			encEnum(0),
			encInt(0),
			encInt(0),
			encBool(false),
			filter,
			encSeq(sel...),
		),
	)
}

func presentFilter(attr string) []byte {
	return encCtx(7, false, []byte(attr))
}

func equalityFilter(attr, value string) []byte {
	return encCtx(3, true, concat(encOctet(attr), encOctet(value)))
}

func andFilter(children ...[]byte) []byte {
	return encCtx(0, true, concat(children...))
}

func orFilter(children ...[]byte) []byte {
	return encCtx(1, true, concat(children...))
}

func notFilter(child []byte) []byte {
	return encCtx(2, true, child)
}
