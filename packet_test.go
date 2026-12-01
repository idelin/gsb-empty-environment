package openpgp

import (
	"bytes"
	"compress/flate"
	"errors"
	"testing"
)

func TestPacketNewFormatPartialAndLengthForms(t *testing.T) {
	body := literalBody([]byte("DATA"))

	partial := []byte{0xcb, 0xe2} // Tag 11, four-octet partial body length.
	partial = append(partial, body[:4]...)
	partial = append(partial, 0xe2)
	partial = append(partial, body[4:8]...)
	partial = append(partial, byte(len(body)-8))
	partial = append(partial, body[8:]...)
	p := mustParseOnePacket(t, partial)
	if p.Tag != TagLiteralData || !bytesEqual(p.Body, body) {
		t.Fatalf("partial packet = tag %s body %x", p.Tag, p.Body)
	}

	fiveByte := []byte{0xcb, 0xff}
	fiveByte = append(fiveByte, 0, 0, 0, byte(len(body)))
	fiveByte = append(fiveByte, body...)
	p = mustParseOnePacket(t, fiveByte)
	if !bytesEqual(p.Body, body) {
		t.Fatalf("five-byte body = %x", p.Body)
	}

	largeBody := literalBody(bytes.Repeat([]byte{'Z'}, 300))
	twoByte := []byte{0xcb}
	n := len(largeBody) - 192
	twoByte = append(twoByte, byte(n>>8)+192, byte(n))
	twoByte = append(twoByte, largeBody...)
	p = mustParseOnePacket(t, twoByte)
	if !bytesEqual(p.Body, largeBody) {
		t.Fatalf("two-byte body length %d", len(p.Body))
	}
}

func TestPacketOldFormatHeaders(t *testing.T) {
	body := literalBody([]byte("OLD"))
	oldOne := append([]byte{0x80 | (byte(TagLiteralData) << 2)}, byte(len(body)))
	oldOne = append(oldOne, body...)
	p := mustParseOnePacket(t, oldOne)
	if p.Format != HeaderOld || !bytesEqual(p.Body, body) {
		t.Fatalf("old one-octet parse: %+v", p)
	}

	uid := []byte("alice@example.test")
	oldTwo := []byte{0x80 | (byte(TagUserID) << 2) | 1, 0, byte(len(uid))}
	oldTwo = append(oldTwo, uid...)
	p = mustParseOnePacket(t, oldTwo)
	if string(p.Body) != string(uid) {
		t.Fatalf("old two-octet body = %q", p.Body)
	}

	oldIndeterminate := []byte{0x80 | (byte(TagLiteralData) << 2) | 3}
	oldIndeterminate = append(oldIndeterminate, body...)
	p = mustParseOnePacket(t, oldIndeterminate)
	if !bytesEqual(p.Body, body) {
		t.Fatalf("old indeterminate body = %x", p.Body)
	}
}

func TestPacketRejectsTruncation(t *testing.T) {
	_, err := ParsePackets([]byte{0xcb, 10, 'b', 0})
	if !errors.Is(err, ErrTruncated) {
		t.Fatalf("truncated definite packet error = %v", err)
	}
	_, err = ParsePackets([]byte{0xcb, 0xe2, 'b', 0, 0, 0})
	if !errors.Is(err, ErrTruncated) {
		t.Fatalf("truncated partial packet error = %v", err)
	}
	_, err = ParsePackets([]byte{0xcb})
	if !errors.Is(err, ErrTruncated) {
		t.Fatalf("missing length error = %v", err)
	}
}

func TestCompressionBombAndNestedCompressionRejected(t *testing.T) {
	var compressed bytes.Buffer
	zw, err := flate.NewWriter(&compressed, flate.BestCompression)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := zw.Write(bytes.Repeat([]byte{'A'}, 32<<10)); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	bombBody := append([]byte{1}, compressed.Bytes()...)
	bomb := encodeNewPacket(TagCompressedData, bombBody)
	if _, err := ParsePackets(bomb, WithMaxCompressedSize(1024)); !errors.Is(err, ErrCompressionBomb) {
		t.Fatalf("compression bomb error = %v", err)
	}

	inner := encodeNewPacket(TagLiteralData, literalBody([]byte("nested")))
	var innerCompressed bytes.Buffer
	zw, err = flate.NewWriter(&innerCompressed, flate.BestCompression)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := zw.Write(inner); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	outerBody := append([]byte{0}, encodeNewPacket(TagCompressedData, append([]byte{1}, innerCompressed.Bytes()...))...)
	outer := encodeNewPacket(TagCompressedData, outerBody)
	if _, err := ParsePackets(outer); !errors.Is(err, ErrNestedCompression) {
		t.Fatalf("nested compression error = %v", err)
	}
}

func TestCompressedChildrenAreExpanded(t *testing.T) {
	inner := encodeNewPacket(TagLiteralData, literalBody([]byte("inside")))
	var compressed bytes.Buffer
	zw, err := flate.NewWriter(&compressed, flate.BestCompression)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := zw.Write(inner); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	p := mustParseOnePacket(t, encodeNewPacket(TagCompressedData, append([]byte{1}, compressed.Bytes()...)))
	if len(p.Children) != 1 || p.Children[0].Tag != TagLiteralData {
		t.Fatalf("compressed children = %+v", p.Children)
	}
	lit, err := ParseLiteralData(p.Children[0])
	if err != nil || string(lit.Data) != "inside" {
		t.Fatalf("literal child: %+v, %v", lit, err)
	}
}

func TestTag9RejectedByDefault(t *testing.T) {
	msg := encodeNewPacket(TagSymmetricEncryptedData, bytes.Repeat([]byte{0}, 32))
	if _, err := ParsePackets(msg); !errors.Is(err, ErrInsecureTag9) {
		t.Fatalf("tag 9 parse error = %v", err)
	}
	p := mustParseOnePacket(t, msg, WithInsecureTag9Parsing())
	if p.Tag != TagSymmetricEncryptedData {
		t.Fatalf("forensic tag = %s", p.Tag)
	}
	if _, err := DecryptSEIPD(p, nil); !errors.Is(err, ErrInsecureTag9) {
		t.Fatalf("tag 9 decrypt error = %v", err)
	}
}
