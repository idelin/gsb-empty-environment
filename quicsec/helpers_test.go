package quicsec

func appendU32BE(b []byte, v uint32) []byte {
	return append(b, byte(v>>24), byte(v>>16), byte(v>>8), byte(v))
}

func mustAppendVarInt(b []byte, v uint64) []byte {
	out, err := AppendVarInt(b, v)
	if err != nil {
		panic(err)
	}
	return out
}

// buildInitial assembles an Initial long header packet with the given
// fields and zero-pads the datagram to total bytes (0 keeps it unpadded).
func buildInitial(total int, dcid, scid, token, payload []byte) []byte {
	b := []byte{0xc0} // form=1, fixed=1, type=Initial, reserved=0
	b = appendU32BE(b, Version1)
	b = append(b, byte(len(dcid)))
	b = append(b, dcid...)
	b = append(b, byte(len(scid)))
	b = append(b, scid...)
	b = mustAppendVarInt(b, uint64(len(token)))
	b = append(b, token...)
	b = mustAppendVarInt(b, uint64(len(payload)))
	b = append(b, payload...)
	if total > len(b) {
		b = append(b, make([]byte, total-len(b))...)
	}
	return b
}

func buildLongWithVersion(typ byte, version uint32, dcid, scid, payload []byte, withLength bool) []byte {
	first := byte(0xc0) | (typ << 4)
	b := []byte{first}
	b = appendU32BE(b, version)
	b = append(b, byte(len(dcid)))
	b = append(b, dcid...)
	b = append(b, byte(len(scid)))
	b = append(b, scid...)
	if withLength {
		b = mustAppendVarInt(b, uint64(len(payload)))
	}
	b = append(b, payload...)
	return b
}

func buildRetry(dcid, scid, rest []byte) []byte {
	b := []byte{0xf0}
	b = appendU32BE(b, Version1)
	b = append(b, byte(len(dcid)))
	b = append(b, dcid...)
	b = append(b, byte(len(scid)))
	b = append(b, scid...)
	return append(b, rest...)
}

func buildShort(dcid []byte, pnLen int, payload []byte) []byte {
	first := byte(0x40) | byte(pnLen-1) // form=0, fixed=1
	b := []byte{first}
	b = append(b, dcid...)
	return append(b, payload...)
}

func buildVN(dcid, scid []byte, versions ...uint32) []byte {
	b := []byte{0x80, 0, 0, 0, 0}
	b = append(b, byte(len(dcid)))
	b = append(b, dcid...)
	b = append(b, byte(len(scid)))
	b = append(b, scid...)
	for _, v := range versions {
		b = appendU32BE(b, v)
	}
	return b
}

// initialPayload returns a payload whose first byte encodes pnLen.
func initialPayload(pnLen, total int) []byte {
	p := make([]byte, total)
	p[0] = byte(pnLen - 1)
	return p
}
