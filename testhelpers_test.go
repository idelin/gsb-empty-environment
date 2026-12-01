package openpgp

import (
	"bytes"
	"crypto"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"encoding/binary"
	"math/big"
	"testing"
	"time"
)

func encodeNewPacket(tag Tag, body []byte) []byte {
	out := []byte{0xc0 | byte(tag)}
	switch {
	case len(body) < 192:
		out = append(out, byte(len(body)))
	case len(body) < 8384:
		n := len(body) - 192
		out = append(out, byte(n>>8)+192, byte(n))
	default:
		out = append(out, 0xff)
		var n [4]byte
		binary.BigEndian.PutUint32(n[:], uint32(len(body)))
		out = append(out, n[:]...)
	}
	return append(out, body...)
}

func literalBody(text []byte) []byte {
	body := []byte{'b', 0, 0, 0, 0, 0}
	return append(body, text...)
}

func subpacket(typ byte, data []byte) []byte {
	n := len(data) + 1
	var length []byte
	switch {
	case n < 192:
		length = []byte{byte(n)}
	case n < 8384:
		v := n - 192
		length = []byte{byte(v>>8) + 192, byte(v)}
	default:
		length = []byte{0xff}
		var b [4]byte
		binary.BigEndian.PutUint32(b[:], uint32(n))
		length = append(length, b[:]...)
	}
	return append(append(length, typ), data...)
}

func uint32Bytes(v uint32) []byte {
	var b [4]byte
	binary.BigEndian.PutUint32(b[:], v)
	return b[:]
}

func mpiBytes(v []byte) []byte {
	for len(v) > 1 && v[0] == 0 {
		v = v[1:]
	}
	bits := 0
	for i, b := range v {
		if b != 0 {
			bits = (len(v)-i-1)*8 + (8 - leadingZeroBits(b))
			break
		}
	}
	out := make([]byte, 2, 2+len(v))
	binary.BigEndian.PutUint16(out, uint16(bits))
	return append(out, v...)
}

func leadingZeroBits(b byte) int {
	n := 0
	for b&0x80 == 0 {
		n++
		b <<= 1
	}
	return n
}

func rsaKeyPacket(t *testing.T, tag Tag, pub *rsa.PublicKey, created uint32) Packet {
	t.Helper()
	body := make([]byte, 6)
	body[0] = 4
	binary.BigEndian.PutUint32(body[1:5], created)
	body[5] = byte(PubKeyRSAEncryptOrSign)
	body = append(body, mpiBytes(pub.N.Bytes())...)
	body = append(body, mpiBytes(big.NewInt(int64(pub.E)).Bytes())...)
	return Packet{Tag: tag, Format: HeaderNew, Body: body}
}

type v4SigSpec struct {
	Type      SignatureType
	Hashed    [][]byte
	Unhashed  [][]byte
	Signer    *rsa.PrivateKey
	PublicKey *rsa.PublicKey
}

func buildV4Signature(t *testing.T, signedData []byte, spec v4SigSpec) (Packet, *Signature) {
	t.Helper()
	var hashed, unhashed []byte
	for _, sp := range spec.Hashed {
		hashed = append(hashed, sp...)
	}
	for _, sp := range spec.Unhashed {
		unhashed = append(unhashed, sp...)
	}
	header := []byte{4, byte(spec.Type), byte(PubKeyRSAEncryptOrSign), byte(HashSHA256)}
	header = append(header, byte(len(hashed)>>8), byte(len(hashed)))
	header = append(header, hashed...)

	h := sha256.New()
	h.Write(signedData)
	h.Write(header)
	h.Write([]byte{4, 0xff})
	headerLen := make([]byte, 4)
	binary.BigEndian.PutUint32(headerLen, uint32(len(header)))
	h.Write(headerLen)
	digest := h.Sum(nil)
	sig, err := rsa.SignPKCS1v15(rand.Reader, spec.Signer, crypto.SHA256, digest)
	if err != nil {
		t.Fatalf("sign: %v", err)
	}

	body := append([]byte(nil), header...)
	body = append(body, byte(len(unhashed)>>8), byte(len(unhashed)))
	body = append(body, unhashed...)
	body = append(body, digest[:2]...)
	body = append(body, mpiBytes(sig)...)
	p := Packet{Tag: TagSignature, Format: HeaderNew, Body: body}
	parsed, err := ParseSignature(body)
	if err != nil {
		t.Fatalf("parse built signature: %v", err)
	}
	return p, parsed
}

func issuerFingerprintSubpacket(key *PublicKey) []byte {
	data := append([]byte{key.Version}, key.Fingerprint...)
	return subpacket(SubpacketIssuerFingerprint, data)
}

func creationTimeSubpacket(unix uint32) []byte {
	return subpacket(SubpacketSignatureCreationTime, uint32Bytes(unix))
}

func keyFlagsSubpacket(flags KeyFlags) []byte {
	return subpacket(SubpacketKeyFlags, []byte{byte(flags)})
}

func embeddedSubpacket(body []byte) []byte {
	return subpacket(SubpacketEmbeddedSignature, body)
}

func testTime(created uint32) time.Time {
	return time.Unix(int64(created)+30, 0).UTC()
}

func mustParseOnePacket(t *testing.T, data []byte, opts ...Option) Packet {
	t.Helper()
	ps, err := ParsePackets(data, opts...)
	if err != nil {
		t.Fatalf("parse packets: %v", err)
	}
	if len(ps) != 1 {
		t.Fatalf("got %d packets, want 1", len(ps))
	}
	return ps[0]
}

func bytesEqual(a, b []byte) bool { return bytes.Equal(a, b) }
