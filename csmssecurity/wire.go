package csmssecurity

import (
	"encoding/binary"
	"fmt"
	"io"
)

const maxWireStringLength = 1 << 20

func writeWireString(w io.Writer, value string) {
	var length [4]byte
	binary.BigEndian.PutUint32(length[:], uint32(len(value)))
	_, _ = w.Write(length[:])
	_, _ = w.Write([]byte(value))
}

func appendWireString(dst []byte, value string) ([]byte, error) {
	if len(value) > maxWireStringLength {
		return nil, fmt.Errorf("%w: wire string is too long", ErrInvalidInput)
	}
	var length [4]byte
	binary.BigEndian.PutUint32(length[:], uint32(len(value)))
	dst = append(dst, length[:]...)
	dst = append(dst, value...)
	return dst, nil
}
