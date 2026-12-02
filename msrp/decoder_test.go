package msrp_test

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"strings"
	"testing"

	"formal.local/w03-d628e1f146/msrp"
)

const (
	testToURI   = "msrp://relay.example:2855/bob-session;tcp"
	testFromURI = "msrp://client.example:5060/alice-session;tcp"
	toSID       = "bob-session"
	fromSID     = "alice-session"
	evilToURI   = "msrp://relay.example:2855/carol-session;tcp"
	evilToSID   = "carol-session"
)

// frameSpec describes one wire frame with canonical CRLF framing:
// headers + blank line + exactly len(payload) body bytes + end line.
type frameSpec struct {
	tid     string
	method  string
	headers []string
	payload []byte
	flag    byte
	endTID  string
	noEndCR bool   // terminate end line with bare LF
	lineEnd string // override all line endings (default CRLF)
}

func (s frameSpec) wire() []byte {
	eol := s.lineEnd
	if eol == "" {
		eol = "\r\n"
	}
	endEOL := eol
	if s.noEndCR && eol == "\r\n" {
		endEOL = "\n"
	}
	var b bytes.Buffer
	fmt.Fprintf(&b, "MSRP %s %s%s", s.tid, s.method, eol)
	for _, h := range s.headers {
		b.WriteString(h)
		b.WriteString(eol)
	}
	b.WriteString(eol) // blank line
	b.Write(s.payload)
	endTID := s.endTID
	if endTID == "" {
		endTID = s.tid
	}
	fmt.Fprintf(&b, "-------%s%c%s", endTID, s.flag, endEOL)
	return b.Bytes()
}

func pathHeaders(to, from, messageID, byteRange string) []string {
	headers := []string{
		"To-Path: " + to,
		"From-Path: " + from,
		"Message-ID: " + messageID,
	}
	if byteRange != "" {
		headers = append(headers, "Byte-Range: "+byteRange)
	}
	return headers
}

func chunkWire(tid, messageID, byteRange string, payload []byte, flag byte) []byte {
	return frameSpec{
		tid:     tid,
		method:  "SEND",
		headers: pathHeaders(testToURI, testFromURI, messageID, byteRange),
		payload: payload,
		flag:    flag,
	}.wire()
}

func requireViolationCode(t *testing.T, err error, code msrp.Code) *msrp.Violation {
	t.Helper()
	var violation *msrp.Violation
	if !errors.As(err, &violation) {
		t.Fatalf("expected *msrp.Violation with code %q, got %T: %v", code, err, err)
	}
	if violation.Code != code {
		t.Fatalf("expected violation code %q, got %q (tid=%s): %v", code, violation.Code, violation.TID, err)
	}
	return violation
}

func decodeOne(t *testing.T, data []byte, opts ...func(*msrp.Options)) (*msrp.Frame, error) {
	t.Helper()
	options := msrp.DefaultOptions()
	for _, apply := range opts {
		apply(&options)
	}
	decoder := msrp.NewDecoder(bytes.NewReader(data), options)
	return decoder.Next()
}

func TestDecoder_HappyPathSingleChunk(t *testing.T) {
	payload := []byte("hello MSRP binary \x00\x01\x02")
	wire := chunkWire("tid-1", "mid-1", fmt.Sprintf("1-%d/%d", len(payload), len(payload)), payload, msrp.FlagComplete)
	frame, err := decodeOne(t, wire)
	if err != nil {
		t.Fatalf("decode failed: %v", err)
	}
	if frame.TID != "tid-1" || frame.Method != "SEND" {
		t.Fatalf("unexpected request line: %s %s", frame.TID, frame.Method)
	}
	if frame.Flag != '$' {
		t.Fatalf("unexpected flag %q", frame.Flag)
	}
	if !bytes.Equal(frame.Payload, payload) {
		t.Fatalf("payload mismatch: got %q want %q", frame.Payload, payload)
	}
	if frame.ToPath.SessionID != toSID || frame.FromPath.SessionID != fromSID {
		t.Fatalf("path session ids wrong: to=%q from=%q", frame.ToPath.SessionID, frame.FromPath.SessionID)
	}
	if frame.MessageID != "mid-1" {
		t.Fatalf("Message-ID=%q", frame.MessageID)
	}
	if frame.ByteRange.Total != int64(len(payload)) || frame.ByteRange.Length() != int64(len(payload)) {
		t.Fatalf("range length/total wrong: %+v", frame.ByteRange)
	}
	if frame.ByteRange.Start != 1 || frame.ByteRange.End != int64(len(payload)) || frame.ByteRange.TotalWild {
		t.Fatalf("bad range bounds: %+v", frame.ByteRange)
	}
	if len(frame.Headers) != 4 {
		t.Fatalf("expected 4 headers, got %d", len(frame.Headers))
	}
}

func TestDecoder_EmptyBodyMarker1_0(t *testing.T) {
	wire := chunkWire("tid-empty", "mid-empty", "1-0/0", nil, msrp.FlagComplete)
	frame, err := decodeOne(t, wire)
	if err != nil {
		t.Fatalf("empty marker frame rejected: %v", err)
	}
	if len(frame.Payload) != 0 || frame.ByteRange.Length() != 0 {
		t.Fatalf("empty body expected, payload=%d rangeLen=%d", len(frame.Payload), frame.ByteRange.Length())
	}
}

func TestDecoder_AllowsWildcardTotal(t *testing.T) {
	payload := []byte("abc")
	wire := chunkWire("tid-w", "mid-w", "1-3/*", payload, msrp.FlagComplete)
	frame, err := decodeOne(t, wire)
	if err != nil {
		t.Fatalf("wildcard total rejected: %v", err)
	}
	if !frame.ByteRange.TotalWild || frame.ByteRange.Total != 0 {
		t.Fatalf("expected TotalWild, got %+v", frame.ByteRange)
	}
}

func TestDecoder_RejectsBadRequestLine(t *testing.T) {
	cases := []struct {
		name string
		wire []byte
		code msrp.Code
	}{
		{
			name: "wrong protocol token",
			wire: frameSpec{tid: "t1", method: "SEND", headers: pathHeaders(testToURI, testFromURI, "m", "1-1/1"), payload: []byte("x"), flag: '$'}.
				withRequestLine("HTTP/1.1 200 OK\r\n"),
			code: msrp.CodeBadRequestLine,
		},
		{
			name: "bad method",
			wire: frameSpec{tid: "t1", method: "FOO", headers: pathHeaders(testToURI, testFromURI, "m", "1-1/1"), payload: []byte("x"), flag: '$'}.wire(),
			code: msrp.CodeBadMethod,
		},
		{
			name: "tid with illegal char",
			wire: frameSpec{tid: "tid-bad!", method: "SEND", headers: pathHeaders(testToURI, testFromURI, "m", "1-1/1"), payload: []byte("x"), flag: '$'}.wire(),
			code: msrp.CodeBadTID,
		},
		{
			name: "tid too long",
			wire: frameSpec{tid: strings.Repeat("a", 65), method: "SEND", headers: pathHeaders(testToURI, testFromURI, "m", "1-1/1"), payload: []byte("x"), flag: '$'}.wire(),
			code: msrp.CodeBadTID,
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, err := decodeOne(t, tc.wire)
			requireViolationCode(t, err, tc.code)
		})
	}
}

// withRequestLine replaces the generated request line (test helper for the
// malformed-protocol case).
func (s frameSpec) withRequestLine(line string) []byte {
	w := s.wire()
	if idx := bytes.IndexByte(w, '\n'); idx >= 0 {
		return append([]byte(line), w[idx+1:]...)
	}
	return w
}

func TestDecoder_TIDAllowedCharset(t *testing.T) {
	long := strings.Repeat("z", 64)
	for _, tid := range []string{"a", "1", "tid.1+2-3=4%5", "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-+=%", long} {
		wire := frameSpec{tid: tid, method: "REPORT", headers: pathHeaders(testToURI, testFromURI, "", ""), payload: nil, flag: '$'}.wire()
		frame, err := decodeOne(t, wire)
		if err != nil {
			t.Fatalf("tid %q should be accepted: %v", tid, err)
		}
		if frame.TID != tid {
			t.Fatalf("tid roundtrip mismatch: %q vs %q", frame.TID, tid)
		}
	}
}

func TestDecoder_HeaderOrderAndDuplicates(t *testing.T) {
	t.Run("to-from must be first two", func(t *testing.T) {
		headers := []string{
			"Message-ID: m1",
			"To-Path: " + testToURI,
			"From-Path: " + testFromURI,
			"Byte-Range: 1-1/1",
		}
		wire := frameSpec{tid: "t1", method: "SEND", headers: headers, payload: []byte("x"), flag: '$'}.wire()
		requireViolationCode(t, decodeErr(t, wire), msrp.CodeHeaderOrder)
	})
	t.Run("missing To-Path", func(t *testing.T) {
		headers := []string{
			"From-Path: " + testFromURI,
			"Message-ID: m1",
		}
		wire := frameSpec{tid: "t1", method: "SEND", headers: headers, payload: nil, flag: '$'}.wire()
		requireViolationCode(t, decodeErr(t, wire), msrp.CodeHeaderOrder)
	})

	duplicates := []struct {
		name    string
		headers []string
	}{
		{
			name: "duplicate Message-ID",
			headers: []string{
				"To-Path: " + testToURI,
				"From-Path: " + testFromURI,
				"Message-ID: m1",
				"Message-ID: m2",
				"Byte-Range: 1-1/1",
			},
		},
		{
			name: "duplicate Byte-Range",
			headers: []string{
				"To-Path: " + testToURI,
				"From-Path: " + testFromURI,
				"Message-ID: m1",
				"Byte-Range: 1-1/1",
				"Byte-Range: 1-1/1",
			},
		},
		{
			name: "duplicate To-Path",
			headers: []string{
				"To-Path: " + testToURI,
				"To-Path: " + evilToURI,
				"From-Path: " + testFromURI,
				"Message-ID: m1",
			},
		},
		{
			name: "duplicate From-Path",
			headers: []string{
				"To-Path: " + testToURI,
				"From-Path: " + testFromURI,
				"From-Path: " + evilToURI,
				"Message-ID: m1",
			},
		},
	}
	for _, tc := range duplicates {
		t.Run(tc.name, func(t *testing.T) {
			wire := frameSpec{tid: "t1", method: "SEND", headers: tc.headers, payload: []byte("x"), flag: '$'}.wire()
			requireViolationCode(t, decodeErr(t, wire), msrp.CodeDuplicateHeader)
		})
	}
}

func decodeErr(t *testing.T, wire []byte) error {
	t.Helper()
	_, err := decodeOne(t, wire)
	return err
}

func TestDecoder_PathURIMustBeMSRP(t *testing.T) {
	badURIs := []string{
		"http://relay.example/path",
		"msrp://",
		"msrp://relay.example", // no session segment
		"msrp://relay.example:99999/sid;tcp",
		"msrp://relay.example/sid;udp",
		"msrp://not a host/sid",
		"ftp://relay.example/sid",
	}
	for _, uri := range badURIs {
		t.Run(uri, func(t *testing.T) {
			headers := []string{
				"To-Path: " + uri,
				"From-Path: " + testFromURI,
				"Message-ID: m1",
			}
			wire := frameSpec{tid: "t1", method: "SEND", headers: headers, payload: nil, flag: '$'}.wire()
			requireViolationCode(t, decodeErr(t, wire), msrp.CodeBadPathURI)
		})
	}

	for _, uri := range []string{
		"msrp://relay.example:2855/bob-session;tcp",
		"msrps://relay.example:2856/bob-session;tls",
		"msrp://127.0.0.1/session_1.2-3+=",
		"msrps://[::1]:2855/ipv6-session;tls",
	} {
		t.Run("ok/"+uri, func(t *testing.T) {
			u, err := msrp.ParsePathURI(uri)
			if err != nil {
				t.Fatalf("valid URI rejected: %v", err)
			}
			if u.SessionID == "" {
				t.Fatalf("empty session id for %s", uri)
			}
		})
	}
}

func TestDecoder_ByteRangeBounds(t *testing.T) {
	badRanges := []string{
		"5-3/10",   // start > end
		"2-0/10",   // end=0 but start != 1
		"1-20/10",  // end > total
		"0-3/10",   // start < 1
		"1-3",      // missing total
		"1-3/",     // empty total
		"x-3/10",   // non-numeric
		"1-3/xx",   // bad total
		"1-3/10/2", // extra slash
	}
	for _, br := range badRanges {
		t.Run(br, func(t *testing.T) {
			_, err := msrp.ParseByteRange(br)
			requireViolationCode(t, err, msrp.CodeBadByteRange)
		})
	}
	good := map[string]int64{
		"1-10/10": 10,
		"1-0/0":   0,
		"1-0/*":   0,
		"7-9/*":   3,
	}
	for raw, length := range good {
		br, err := msrp.ParseByteRange(raw)
		if err != nil {
			t.Fatalf("range %q rejected: %v", raw, err)
		}
		if br.Length() != length {
			t.Fatalf("range %q length=%d want %d", raw, br.Length(), length)
		}
	}
}

func TestDecoder_BareLFRejected(t *testing.T) {
	wire := chunkWire("tid-lf", "mid-lf", "1-1/1", []byte("x"), msrp.FlagComplete)
	wire = bytes.ReplaceAll(wire, []byte("\r\n"), []byte("\n"))
	requireViolationCode(t, decodeErr(t, wire), msrp.CodeBareLineEnding)

	// Only the end line uses a bare LF while headers use CRLF.
	wire = frameSpec{
		tid:     "tid-endlf",
		method:  "SEND",
		headers: pathHeaders(testToURI, testFromURI, "mid", "1-1/1"),
		payload: []byte("x"),
		flag:    '$',
		noEndCR: true,
	}.wire()
	// The ranged path reads the end line via strict CRLF reader; the bare-LF
	// end line is reported as bare line ending (embedded scan finds nothing
	// because payload is just "x").
	requireViolationCode(t, decodeErr(t, wire), msrp.CodeBareLineEnding)
}

func TestDecoder_EndTIDMismatch(t *testing.T) {
	wire := frameSpec{
		tid:     "req-tid",
		method:  "SEND",
		headers: pathHeaders(testToURI, testFromURI, "mid", "1-1/1"),
		payload: []byte("x"),
		flag:    '$',
		endTID:  "other-tid",
	}.wire()
	requireViolationCode(t, decodeErr(t, wire), msrp.CodeEndTIDMismatch)
}

// TestSmuggling_ForgedEndLineLengthMismatch covers the core anti-smuggling
// check: a forged end line appears early inside the declared Byte-Range
// payload, followed by a smuggled second MSRP request. The decoder must
// reject the whole frame as a range/delimiter mismatch and must never emit
// the smuggled request as a frame.
func TestSmuggling_ForgedEndLineLengthMismatch(t *testing.T) {
	stream := mismatchSmuggleStream(t)
	decoder := msrp.NewDecoder(bytes.NewReader(stream), msrp.DefaultOptions())
	frame, err := decoder.Next()
	if frame != nil {
		t.Fatalf("expected no frame on smuggle attempt, got tid=%q", frame.TID)
	}
	violation := requireViolationCode(t, err, msrp.CodeRangeMismatch)
	if !strings.Contains(violation.Detail, "forged end line") {
		t.Fatalf("unexpected violation detail: %s", violation.Detail)
	}

	// The stream must not yield the smuggled request as a second frame.
	if _, nextErr := decoder.Next(); nextErr == nil {
		t.Fatal("decoder continued after fatal violation and emitted another frame")
	}
}

// mismatchSmuggleStream builds the textbook delimiter-smuggling byte stream:
// an outer SEND whose Byte-Range declares a long payload, a forged outer end
// line placed early inside that payload, a complete smuggled second MSRP
// request, and the real outer end line afterwards.
func mismatchSmuggleStream(t *testing.T) []byte {
	t.Helper()
	const outerTID = "outer-tid"
	prefix := []byte("PRE-FORGE-BODY") // 15 bytes before the forged delimiter
	forgedEnd := []byte("-------" + outerTID + "$\r\n")

	smuggled := frameSpec{
		tid:     "smuggled-tid",
		method:  "SEND",
		headers: pathHeaders(evilToURI, testFromURI, "smuggled-mid", "1-6/6"),
		payload: []byte("SECRET"),
		flag:    msrp.FlagComplete,
	}.wire()

	attackBody := make([]byte, 0, len(prefix)+len(forgedEnd)+len(smuggled))
	attackBody = append(attackBody, prefix...)
	attackBody = append(attackBody, forgedEnd...)
	attackBody = append(attackBody, smuggled...)
	// Declare a range long enough that length-anchored consumption crosses
	// the forged delimiter into the smuggled request.
	declaredLength := int64(len(prefix) + len(forgedEnd) + 40)
	rangeHeader := fmt.Sprintf("1-%d/200", declaredLength)

	var stream bytes.Buffer
	fmt.Fprintf(&stream, "MSRP %s SEND\r\n", outerTID)
	for _, h := range pathHeaders(testToURI, testFromURI, "outer-mid", rangeHeader) {
		stream.WriteString(h)
		stream.WriteString("\r\n")
	}
	stream.WriteString("\r\n")
	stream.Write(attackBody)
	fmt.Fprintf(&stream, "-------%s$\r\n", outerTID) // real outer end line
	return stream.Bytes()
}

// TestSmuggling_EmbeddedForgedDelimiterRejected covers the consistent-range
// embedding topology: the attacker wraps a forged end line plus a full second
// request inside a payload whose Byte-Range length matches the outer boundary.
// Length anchoring alone would treat the embed as payload; the reconciler
// detects the end-delimiter-shaped line inside the body and fails closed.
func TestSmuggling_EmbeddedForgedDelimiterRejected(t *testing.T) {
	const outerTID = "outer-tid-2"
	forgedEnd := []byte("-------" + outerTID + "$\r\n")
	smuggled := frameSpec{
		tid:     "smuggled-tid-2",
		method:  "SEND",
		headers: pathHeaders(testToURI, testFromURI, "smuggled-mid-2", "1-6/6"),
		payload: []byte("SECRET"),
		flag:    msrp.FlagComplete,
	}.wire()
	embedded := append(append([]byte{}, forgedEnd...), smuggled...)

	wire := frameSpec{
		tid:    outerTID,
		method: "SEND",
		headers: pathHeaders(testToURI, testFromURI, "outer-mid-2",
			fmt.Sprintf("1-%d/%d", len(embedded), len(embedded))),
		payload: embedded,
		flag:    msrp.FlagComplete,
	}.wire()

	frame, err := decodeOne(t, wire)
	if frame != nil {
		t.Fatalf("embedded smuggle must be rejected, but frame tid=%q payload contains smuggled request", frame.TID)
	}
	requireViolationCode(t, err, msrp.CodeForgedDelimiter)
}

func TestDecoder_StreamsMultipleFrames(t *testing.T) {
	var stream bytes.Buffer
	stream.Write(chunkWire("t1", "m1", "1-2/2", []byte("ab"), '$'))
	stream.Write(chunkWire("t2", "m2", "1-2/2", []byte("cd"), '$'))
	decoder := msrp.NewDecoder(&stream, msrp.DefaultOptions())
	var tids []string
	for {
		frame, err := decoder.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			t.Fatalf("Next failed: %v", err)
		}
		tids = append(tids, frame.TID)
	}
	if strings.Join(tids, ",") != "t1,t2" {
		t.Fatalf("expected t1,t2 got %v", tids)
	}
	if decoder.Frames != 2 {
		t.Fatalf("Frames counter=%d", decoder.Frames)
	}
}
