package openpgp

import (
	"bytes"
	"crypto/cipher"
	"crypto/rand"
	"crypto/sha1"
	"errors"
	"testing"
)

func buildSEIPD(t *testing.T, block cipher.Block, content []byte) Packet {
	t.Helper()
	blockSize := block.BlockSize()
	prefix := make([]byte, blockSize+2)
	if _, err := rand.Read(prefix[:blockSize]); err != nil {
		t.Fatal(err)
	}
	prefix[blockSize] = prefix[0]
	prefix[blockSize+1] = prefix[1]

	plain := append([]byte(nil), prefix...)
	plain = append(plain, content...)
	h := sha1.New()
	h.Write(plain)
	h.Write([]byte{0xd3, 0x14})
	plain = append(plain, 0xd3, 0x14)
	plain = append(plain, h.Sum(nil)...)

	ciphertext := make([]byte, len(plain))
	cipher.NewCFBEncrypter(block, make([]byte, blockSize)).XORKeyStream(ciphertext, plain)
	body := append([]byte{1}, ciphertext...)
	return Packet{Tag: TagSEIPD, Format: HeaderNew, Body: body}
}

func TestSEIPDMDCValid(t *testing.T) {
	key := bytes.Repeat([]byte{0x42}, 32)
	block, err := CipherForAlgorithm(SymmetricAES256, key)
	if err != nil {
		t.Fatal(err)
	}
	literal := encodeNewPacket(TagLiteralData, literalBody([]byte("authenticated message")))
	p := buildSEIPD(t, block, literal)

	packets, err := DecryptAndParseSEIPD(p, block)
	if err != nil {
		t.Fatalf("decrypt: %v", err)
	}
	if len(packets) != 1 {
		t.Fatalf("got %d inner packets", len(packets))
	}
	lit, err := ParseLiteralData(packets[0])
	if err != nil {
		t.Fatal(err)
	}
	if string(lit.Data) != "authenticated message" {
		t.Fatalf("plaintext = %q", lit.Data)
	}
}

func TestSEIPDMDCTailTamperRejected(t *testing.T) {
	key := bytes.Repeat([]byte{0x24}, 32)
	block, err := CipherForAlgorithm(SymmetricAES256, key)
	if err != nil {
		t.Fatal(err)
	}
	p := buildSEIPD(t, block, []byte("do not release"))
	p.Body[len(p.Body)-1] ^= 0x01
	plain, err := DecryptSEIPD(p, block)
	if !errors.Is(err, ErrMDCMismatch) {
		t.Fatalf("tampered MDC error = %v", err)
	}
	if plain != nil {
		t.Fatalf("plaintext escaped after failed MDC: %x", plain)
	}

	short := Packet{Tag: TagSEIPD, Body: append([]byte{1}, p.Body[1:len(p.Body)-22]...)}
	plain, err = DecryptSEIPD(short, block)
	if !errors.Is(err, ErrMissingMDC) {
		t.Fatalf("missing MDC error = %v", err)
	}
	if plain != nil {
		t.Fatalf("plaintext escaped with missing MDC: %x", plain)
	}
}

func TestSEIPDWrongVersionRejected(t *testing.T) {
	p := Packet{Tag: TagSEIPD, Body: []byte{2}}
	if _, err := DecryptSEIPD(p, nil); !errors.Is(err, ErrUnsupportedSEIPDVersion) {
		t.Fatalf("version 2 error = %v", err)
	}
	if _, err := ParsePackets(encodeNewPacket(TagSEIPD, []byte{2, 0})); !errors.Is(err, ErrUnsupportedSEIPDVersion) {
		t.Fatalf("packet parser version 2 error = %v", err)
	}
}

func TestSEIPDCheckBytesTamperRejected(t *testing.T) {
	key := bytes.Repeat([]byte{0x73}, 16)
	block, err := CipherForAlgorithm(SymmetricAES128, key)
	if err != nil {
		t.Fatal(err)
	}
	p := buildSEIPD(t, block, []byte("check-bytes"))
	// Flipping the first ciphertext octet corrupts both the random prefix and
	// the duplicated check bytes, so the check fails before any plaintext is
	// returned.
	p.Body[1] ^= 0x80
	plain, err := DecryptSEIPD(p, block)
	if !errors.Is(err, ErrSEIPDCheckBytes) {
		t.Fatalf("check-byte tamper error = %v", err)
	}
	if plain != nil {
		t.Fatalf("plaintext escaped on check-byte failure: %x", plain)
	}
}
