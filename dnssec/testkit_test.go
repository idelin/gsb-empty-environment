package dnssec

import (
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/sha512"
	"encoding/base32"
	"encoding/binary"
	"testing"
	"time"
)

func testNow() time.Time {
	return time.Date(2026, time.December, 2, 12, 0, 0, 0, time.UTC)
}

func mustEncodeTest(t *testing.T, name string) []byte {
	t.Helper()
	wire, err := EncodeName(name)
	if err != nil {
		t.Fatalf("EncodeName(%q): %v", name, err)
	}
	return wire
}

func appendU16(buf []byte, value uint16) []byte {
	var encoded [2]byte
	binary.BigEndian.PutUint16(encoded[:], value)
	return append(buf, encoded[:]...)
}

func appendU32(buf []byte, value uint32) []byte {
	var encoded [4]byte
	binary.BigEndian.PutUint32(encoded[:], value)
	return append(buf, encoded[:]...)
}

type testQuestionWire struct {
	Name  []byte
	Type  uint16
	Class uint16
}

type testRRWire struct {
	Name  []byte
	Type  uint16
	Class uint16
	TTL   uint32
	RData []byte
}

func appendTestQuestion(buf []byte, question testQuestionWire) []byte {
	buf = append(buf, question.Name...)
	buf = appendU16(buf, question.Type)
	buf = appendU16(buf, question.Class)
	return buf
}

func appendTestRR(buf []byte, rr testRRWire) []byte {
	buf = append(buf, rr.Name...)
	buf = appendU16(buf, rr.Type)
	buf = appendU16(buf, rr.Class)
	buf = appendU32(buf, rr.TTL)
	buf = appendU16(buf, uint16(len(rr.RData)))
	buf = append(buf, rr.RData...)
	return buf
}

func buildTestMessage(id uint16, flags uint16, questions []testQuestionWire, answer, authority, additional []testRRWire) []byte {
	buf := make([]byte, 0, 12)
	buf = appendU16(buf, id)
	buf = appendU16(buf, flags)
	buf = appendU16(buf, uint16(len(questions)))
	buf = appendU16(buf, uint16(len(answer)))
	buf = appendU16(buf, uint16(len(authority)))
	buf = appendU16(buf, uint16(len(additional)))
	for _, question := range questions {
		buf = appendTestQuestion(buf, question)
	}
	for _, rr := range answer {
		buf = appendTestRR(buf, rr)
	}
	for _, rr := range authority {
		buf = appendTestRR(buf, rr)
	}
	for _, rr := range additional {
		buf = appendTestRR(buf, rr)
	}
	return buf
}

func appendRRSIGRData(buf []byte, sig *RRSIG, signerWire []byte) []byte {
	buf = appendU16(buf, sig.TypeCovered)
	buf = append(buf, sig.Algorithm)
	buf = append(buf, sig.Labels)
	buf = appendU32(buf, sig.OriginalTTL)
	buf = appendU32(buf, sig.Expiration)
	buf = appendU32(buf, sig.Inception)
	buf = appendU16(buf, sig.KeyTag)
	buf = append(buf, signerWire...)
	buf = append(buf, sig.Signature...)
	return buf
}

func testValidityTimes() (inception, expiration uint32) {
	inception = uint32(time.Date(2026, time.November, 1, 0, 0, 0, 0, time.UTC).Unix())
	expiration = uint32(time.Date(2027, time.January, 1, 0, 0, 0, 0, time.UTC).Unix())
	return
}

func ecdsaPublicKeyWire(key *ecdsa.PublicKey, coordinateSize int) []byte {
	out := make([]byte, 1+2*coordinateSize)
	out[0] = 0x04
	x := key.X.FillBytes(make([]byte, coordinateSize))
	y := key.Y.FillBytes(make([]byte, coordinateSize))
	copy(out[1:1+coordinateSize], x)
	copy(out[1+coordinateSize:], y)
	return out
}

func rsaPublicKeyWire(key *rsa.PublicKey) []byte {
	exponent := bigIntToBytes(key.E)
	modulus := key.N.Bytes()
	if len(exponent) == 0 || len(exponent) > 255 {
		encodedLength := make([]byte, 2)
		binary.BigEndian.PutUint16(encodedLength, uint16(len(exponent)))
		out := []byte{0}
		out = append(out, encodedLength...)
		out = append(out, exponent...)
		out = append(out, modulus...)
		return out
	}
	out := []byte{byte(len(exponent))}
	out = append(out, exponent...)
	out = append(out, modulus...)
	return out
}

func bigIntToBytes(value int) []byte {
	if value == 0 {
		return []byte{0}
	}
	var out []byte
	for value > 0 {
		out = append([]byte{byte(value & 0xff)}, out...)
		value >>= 8
	}
	return out
}

func signECDSAInput(t *testing.T, key *ecdsa.PrivateKey, input []byte, coordinateSize int) []byte {
	t.Helper()
	var digest []byte
	if key.Curve == elliptic.P384() {
		sum := sha512.Sum384(input)
		digest = sum[:]
		coordinateSize = 48
	} else {
		sum := sha256.Sum256(input)
		digest = sum[:]
		coordinateSize = 32
	}
	r, s, err := ecdsa.Sign(rand.Reader, key, digest[:])
	if err != nil {
		t.Fatalf("ecdsa.Sign: %v", err)
	}
	out := make([]byte, 2*coordinateSize)
	r.FillBytes(out[:coordinateSize])
	s.FillBytes(out[coordinateSize:])
	return out
}

func newECDSAKey(t *testing.T, algorithm uint8) *ecdsa.PrivateKey {
	t.Helper()
	curve := elliptic.P256()
	if algorithm == AlgECDSAP384SHA384 {
		curve = elliptic.P384()
	}
	key, err := ecdsa.GenerateKey(curve, rand.Reader)
	if err != nil {
		t.Fatalf("GenerateKey: %v", err)
	}
	return key
}

func newEd25519Key(t *testing.T) ed25519.PrivateKey {
	t.Helper()
	_, private, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatalf("ed25519.GenerateKey: %v", err)
	}
	return private
}

func encodeTypeBitmap(types ...uint16) []byte {
	windows := make(map[uint8]map[uint8]bool)
	for _, qtype := range types {
		window := uint8(qtype >> 8)
		bit := uint8(qtype & 0xff)
		if windows[window] == nil {
			windows[window] = make(map[uint8]bool)
		}
		windows[window][bit] = true
	}
	var bitmap []byte
	for window := uint8(0); window < 255; window++ {
		bits, ok := windows[window]
		if !ok {
			continue
		}
		maxBit := uint8(0)
		for bit := range bits {
			if bit > maxBit {
				maxBit = bit
			}
		}
		length := int(maxBit/8) + 1
		bitmap = append(bitmap, window, uint8(length))
		block := make([]byte, length)
		for bit := range bits {
			block[bit/8] |= byte(0x80 >> (bit % 8))
		}
		bitmap = append(bitmap, block...)
	}
	return bitmap
}

func nsec3RData(salt, nextHash []byte, iterations uint16, bitmap []byte) []byte {
	rd := []byte{NSEC3HashSHA1, 0}
	rd = appendU16(rd, iterations)
	rd = append(rd, byte(len(salt)))
	rd = append(rd, salt...)
	rd = append(rd, byte(len(nextHash)))
	rd = append(rd, nextHash...)
	rd = append(rd, bitmap...)
	return rd
}

func nsec3OwnerWire(zoneWire, ownerHash []byte) []byte {
	encoded := base32StdNoPadding(ownerHash)
	if len(encoded) > 63 {
		panic("NSEC3 owner base32 label too long")
	}
	out := []byte{byte(len(encoded))}
	out = append(out, encoded...)
	out = append(out, zoneWire...)
	return out
}

func base32StdNoPadding(input []byte) []byte {
	return []byte(base32.NewEncoding("ABCDEFGHIJKLMNOPQRSTUVWXYZ234567").WithPadding(base32.NoPadding).EncodeToString(input))
}
