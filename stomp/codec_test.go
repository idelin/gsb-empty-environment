package stomp

import (
	"bytes"
	"io"
	"strings"
	"testing"
)

// slowReader returns at most maxChunk bytes per Read and occasionally returns
// zero-length reads, exercising the half-packet / glued-packet streaming path.
type slowReader struct {
	data     []byte
	maxChunk int
	pos      int
}

func (r *slowReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.data) {
		return 0, io.EOF
	}
	n := r.maxChunk
	if n > len(p) {
		n = len(p)
	}
	if remaining := len(r.data) - r.pos; n > remaining {
		n = remaining
	}
	copy(p, r.data[r.pos:r.pos+n])
	r.pos += n
	return n, nil
}

func TestHeaderEscapeRoundTrip(t *testing.T) {
	original := NewHeader(
		"plain", "value",
		"tricky", "a:b\rc\nd\\e",
		"spaces", "  keep  both  ",
	)
	encoded, err := Encode(&Frame{Command: CmdSend, Header: original, Body: []byte("x")})
	if err != nil {
		t.Fatalf("encode: %v", err)
	}
	if !bytes.Contains(encoded, []byte(`tricky:a\cb\rc\nd\\e`)) {
		t.Fatalf("escaping wrong: %q", encoded)
	}
	frame, err := NewDecoder(bytes.NewReader(encoded)).Read()
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	got, ok := frame.Header.Get("tricky")
	if !ok || got != "a:b\rc\nd\\e" {
		t.Fatalf("round trip mismatch: %q", got)
	}
	got, _ = frame.Header.Get("spaces")
	if got != "  keep  both  " {
		t.Fatalf("whitespace was truncated: %q", got)
	}
}

func TestHeaderInvalidEscape(t *testing.T) {
	raw := []byte("SEND\nk:a\\tb\n\n\x00")
	_, err := NewDecoder(bytes.NewReader(raw)).Read()
	if err == nil {
		t.Fatal("expected error for undefined escape sequence")
	}

	raw = []byte("SEND\nk:trailing\\\n\n\x00")
	_, err = NewDecoder(bytes.NewReader(raw)).Read()
	if err == nil {
		t.Fatal("expected error for trailing backslash")
	}
}

func TestDuplicateHeadersFirstWins(t *testing.T) {
	raw := []byte("SEND\n" +
		"destination:/queue/a\n" +
		"destination:/queue/b\n" +
		"x:1\n" +
		"x:2\n" +
		"\n\x00")
	frame, err := NewDecoder(bytes.NewReader(raw)).Read()
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if got, _ := frame.Header.Get("destination"); got != "/queue/a" {
		t.Fatalf("first-occurrence rule violated: %q", got)
	}
	if got, _ := frame.Header.Get("x"); got != "1" {
		t.Fatalf("first-occurrence rule violated: %q", got)
	}
	if frame.Header.Len() != 2 {
		t.Fatalf("duplicate entries must be discarded, got %d", frame.Header.Len())
	}

	h := NewHeader("a", "1")
	h.Add("a", "2")
	if got, _ := h.Get("a"); got != "1" {
		t.Fatal("Add must not shadow the first occurrence")
	}
	h.Set("a", "9")
	if got, _ := h.Get("a"); got != "9" || h.Len() != 1 {
		t.Fatal("Set must replace first and remove later occurrences")
	}
}

func TestCRLFAndLoneCR(t *testing.T) {
	raw := []byte("SEND\r\nk:v\r\n\r\nbody\x00")
	frame, err := NewDecoder(bytes.NewReader(raw)).Read()
	if err != nil {
		t.Fatalf("CRLF frame failed: %v", err)
	}
	if got, _ := frame.Header.Get("k"); got != "v" {
		t.Fatalf("header parse wrong: %q", got)
	}
	if string(frame.Body) != "body" {
		t.Fatalf("body wrong: %q", frame.Body)
	}

	raw = []byte("SEND\nk:v\rx\n\n\x00")
	if _, err := NewDecoder(bytes.NewReader(raw)).Read(); err == nil {
		t.Fatal("lone CR inside a line must be a protocol error")
	}
}

func TestBinaryContentLengthBody(t *testing.T) {
	body := []byte{0x00, 0x01, 0x00, 'a', 0xff, 0x00}
	raw := []byte("MESSAGE\n" +
		"content-length:" + itoa(len(body)) + "\n" +
		"content-type:application/octet-stream\n" +
		"\n")
	raw = append(raw, body...)
	raw = append(raw, 0)

	frame, err := NewDecoder(bytes.NewReader(raw)).Read()
	if err != nil {
		t.Fatalf("decode binary frame: %v", err)
	}
	if !bytes.Equal(frame.Body, body) {
		t.Fatalf("binary body mismatch: %v", frame.Body)
	}

	// Re-encoding must reproduce the exact bytes including NUL octets.
	out, err := Encode(frame)
	if err != nil {
		t.Fatalf("encode: %v", err)
	}
	again, err := NewDecoder(bytes.NewReader(out)).Read()
	if err != nil {
		t.Fatalf("re-decode: %v", err)
	}
	if !bytes.Equal(again.Body, body) {
		t.Fatalf("binary round trip mismatch: %v", again.Body)
	}
}

func TestEncoderAddsContentLengthForNULBody(t *testing.T) {
	body := []byte("a\x00b")
	out, err := Encode(&Frame{Command: CmdMessage, Body: body})
	if err != nil {
		t.Fatalf("encode: %v", err)
	}
	frame, err := NewDecoder(bytes.NewReader(out)).Read()
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if cl, _ := frame.Header.Get(HeaderContentLength); cl != "3" {
		t.Fatalf("content-length not derived: %q", cl)
	}
	if !bytes.Equal(frame.Body, body) {
		t.Fatalf("body mismatch: %v", frame.Body)
	}

	_, err = Encode(&Frame{
		Command: CmdSend,
		Header:  NewHeader(HeaderContentLength, "99"),
		Body:    []byte("x"),
	})
	if err == nil {
		t.Fatal("mismatched content-length must be rejected")
	}
}

func TestTextBodyRunsUntilNUL(t *testing.T) {
	raw := []byte("SEND\ndestination:/q\n\nhello world\x00")
	frame, err := NewDecoder(bytes.NewReader(raw)).Read()
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if string(frame.Body) != "hello world" {
		t.Fatalf("text body wrong: %q", frame.Body)
	}

	// NUL in a content-length-free body terminates the frame; the following
	// frame must still decode cleanly (glued packets).
	glued := append([]byte("SEND\n\nab\x00"), []byte("SEND\n\ncd\x00")...)
	dec := NewDecoder(bytes.NewReader(glued))
	f1, err := dec.Read()
	if err != nil || f1 == nil || string(f1.Body) != "ab" {
		t.Fatalf("first glued frame: %v %+v", err, f1)
	}
	f2, err := dec.Read()
	if err != nil || f2 == nil || string(f2.Body) != "cd" {
		t.Fatalf("second glued frame: %v %+v", err, f2)
	}
}

func TestHeartbeatsAndStreaming(t *testing.T) {
	raw := []byte("\n\r\n\nSEND\nk:v\n\nbody\x00\n\r\n" +
		"MESSAGE\ncontent-length:2\n\n\x00\x01\x00")
	dec := NewDecoder(&slowReader{data: raw, maxChunk: 3})

	f1, err := dec.Read()
	if err != nil {
		t.Fatalf("frame after heartbeats: %v", err)
	}
	if f1.Command != CmdSend || string(f1.Body) != "body" {
		t.Fatalf("unexpected frame: %+v", f1)
	}
	f2, err := dec.Read()
	if err != nil {
		t.Fatalf("binary frame after heartbeat EOL: %v", err)
	}
	if !bytes.Equal(f2.Body, []byte{0, 1}) {
		t.Fatalf("binary body wrong: %v", f2.Body)
	}
	// Three blank lines precede the first frame; the EOL right after the
	// first frame's NUL is the frame's optional trailing EOL, not a heartbeat;
	// one remaining blank line counts as the fourth heartbeat.
	if dec.Heartbeats != 4 {
		t.Fatalf("heartbeat count wrong: %d", dec.Heartbeats)
	}
}

func TestOptionalEOLAfterNUL(t *testing.T) {
	// Frames glued together using CRLF and LF as the optional post-NUL EOL.
	raw := []byte("SEND\n\nab\x00\r\n" + "SEND\n\ncd\x00\n" + "SEND\n\nef\x00")
	dec := NewDecoder(&slowReader{data: raw, maxChunk: 1})
	for _, want := range []string{"ab", "cd", "ef"} {
		f, err := dec.Read()
		if err != nil {
			t.Fatalf("read %q: %v", want, err)
		}
		if string(f.Body) != want {
			t.Fatalf("body mismatch: got %q want %q", f.Body, want)
		}
	}
	if dec.Heartbeats != 0 {
		t.Fatalf("post-NUL EOL must not count as heartbeat: %d", dec.Heartbeats)
	}
}

func TestDecoderSizeLimits(t *testing.T) {
	dec := NewDecoder(strings.NewReader("SEND\nk:v\n\nbody\x00"))
	dec.MaxHeaderBytes = 4
	if _, err := dec.Read(); err != ErrFrameTooLarge {
		t.Fatalf("header limit: got %v", err)
	}

	dec = NewDecoder(strings.NewReader("SEND\n\n12345\x00"))
	dec.MaxBodyBytes = 3
	if _, err := dec.Read(); err != ErrFrameTooLarge {
		t.Fatalf("body limit: got %v", err)
	}
}

func TestMissingNULAfterContentLength(t *testing.T) {
	raw := []byte("SEND\ncontent-length:2\n\nabX")
	if _, err := NewDecoder(bytes.NewReader(raw)).Read(); err == nil {
		t.Fatal("missing terminating NUL must error")
	}
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}
