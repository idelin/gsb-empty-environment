package msrp_test

import (
	"bytes"
	"errors"
	"fmt"
	"testing"

	"formal.local/w03-d628e1f146/msrp"
)

// TestScenario1_NormalMultiChunkOutOfOrderReassembly covers the happy path:
// a binary message split into chunks whose Byte-Range intervals arrive in
// random order; the reassembler yields the exact original bytes.
func TestScenario1_NormalMultiChunkOutOfOrderReassembly(t *testing.T) {
	registry := msrp.NewSessionRegistry()
	if err := registry.BindPair("scn-conn", []string{fromSID}, []string{toSID}); err != nil {
		t.Fatal(err)
	}
	relay := msrp.NewRelay(registry, msrp.DefaultOptions(), msrp.Config{
		MaxMessageBytes:       1 << 20,
		MaxConcurrentMessages: 8,
	})

	original := []byte("RCS-rich-media-block-0123456789-abcdefghijklmnopqrstuvwxyz")
	const n = 7
	step := (len(original) + n - 1) / n
	var wires [][]byte
	for i := 0; i < n; i++ {
		start := i * step
		end := start + step
		if start >= len(original) {
			break
		}
		if end > len(original) {
			end = len(original)
		}
		flag := byte(msrp.FlagMore)
		if end == len(original) {
			flag = msrp.FlagComplete
		}
		wires = append(wires, chunkWire(
			fmt.Sprintf("scn1-tid-%d", i), "scn1-mid",
			fmt.Sprintf("%d-%d/%d", start+1, end, len(original)),
			original[start:end], flag))
	}

	// Shuffle with a fixed permutation (reverse).
	var stream bytes.Buffer
	for i := len(wires) - 1; i >= 0; i-- {
		stream.Write(wires[i])
	}

	var got []byte
	report, err := relay.ProcessStream("scn-conn", &stream, func(m *msrp.Message) error {
		got = append(got, m.Data...)
		return nil
	})
	if err != nil {
		t.Fatalf("ProcessStream: %v", err)
	}
	if report.Messages != 1 {
		t.Fatalf("expected exactly 1 message, report=%+v", report)
	}
	if !bytes.Equal(got, original) {
		t.Fatalf("reassembled content mismatch:\n got %q\nwant %q", got, original)
	}
}

// TestScenario2_BodyForgedEndLineSmugglingIntercepted covers delimiter
// smuggling: a forged end line inside the declared payload plus a smuggled
// second request must cause immediate frame rejection, never a second frame.
func TestScenario2_BodyForgedEndLineSmugglingIntercepted(t *testing.T) {
	attack := mismatchSmuggleStream(t)
	decoder := msrp.NewDecoder(bytes.NewReader(attack), msrp.DefaultOptions())
	frame, err := decoder.Next()
	if frame != nil {
		t.Fatalf("smuggle frame must not be accepted, got tid=%q", frame.TID)
	}
	requireViolationCode(t, err, msrp.CodeRangeMismatch)

	// The smuggled request must never be decoded as a subsequent frame.
	if _, err := decoder.Next(); err == nil {
		t.Fatal("smuggled second MSRP request was decoded as a frame")
	}

	// The Relay surface treats the same violation as fatal to the stream.
	registry := msrp.NewSessionRegistry()
	if err := registry.BindPair("scn2-conn", []string{fromSID}, []string{toSID}); err != nil {
		t.Fatal(err)
	}
	relay := msrp.NewRelay(registry, msrp.DefaultOptions(), msrp.DefaultConfig())
	_, err = relay.ProcessStream("scn2-conn", bytes.NewReader(attack), nil)
	var violation *msrp.Violation
	if !errors.As(err, &violation) {
		t.Fatalf("relay expected Violation, got %v", err)
	}
}

// TestScenario3_DuplicateCriticalHeadersRejected covers rejection of
// repeated Message-ID / Byte-Range / To-Path / From-Path headers.
func TestScenario3_DuplicateCriticalHeadersRejected(t *testing.T) {
	cases := map[string][]string{
		"Message-ID": {
			"To-Path: " + testToURI,
			"From-Path: " + testFromURI,
			"Message-ID: dup-1",
			"Message-ID: dup-2",
		},
		"Byte-Range": {
			"To-Path: " + testToURI,
			"From-Path: " + testFromURI,
			"Message-ID: dup-mid",
			"Byte-Range: 1-1/1",
			"Byte-Range: 1-1/1",
		},
		"To-Path": {
			"To-Path: " + testToURI,
			"To-Path: " + evilToURI,
			"From-Path: " + testFromURI,
			"Message-ID: dup-mid",
		},
		"From-Path": {
			"To-Path: " + testToURI,
			"From-Path: " + testFromURI,
			"From-Path: " + evilToURI,
			"Message-ID: dup-mid",
		},
	}
	for name, headers := range cases {
		t.Run(name, func(t *testing.T) {
			wire := frameSpec{
				tid: "scn3-tid", method: "SEND", headers: headers,
				payload: []byte("x"), flag: msrp.FlagComplete,
			}.wire()
			_, err := msrp.NewDecoder(bytes.NewReader(wire), msrp.DefaultOptions()).Next()
			requireViolationCode(t, err, msrp.CodeDuplicateHeader)
		})
	}
}

// TestScenario4_OverlappingChunkContentConflictDetected covers overlap with
// a single-byte disagreement: immediate tamper verdict, message voided and
// blacklisted, no silent overwrite.
func TestScenario4_OverlappingChunkContentConflictDetected(t *testing.T) {
	re, _ := newAuthorizedReassembler(t, msrp.DefaultConfig())
	key := msrp.MessageKey{ConnID: "conn-1", ToPath: toSID, FromPath: fromSID, MessageID: "scn4-mid"}

	first := chunkWire("scn4-a", key.MessageID, "1-10/20", []byte("0123456789"), msrp.FlagMore)
	if _, err := acceptWire(t, re, key.ConnID, first); err != nil {
		t.Fatalf("first chunk: %v", err)
	}

	// Overlap [6,10]: stored bytes "56789" vs incoming "XX789" (one-byte diff at offset 6).
	conflict := chunkWire("scn4-b", key.MessageID, "6-15/20", []byte("XX789ABCDE"), msrp.FlagMore)
	_, err := acceptWire(t, re, key.ConnID, conflict)
	var conflictErr *msrp.ConflictError
	if !errors.As(err, &conflictErr) {
		t.Fatalf("expected ConflictError, got %v", err)
	}
	if conflictErr.Offset != 6 || conflictErr.Existing != '5' || conflictErr.Incoming != 'X' {
		t.Fatalf("conflict pinpoint wrong: %+v", conflictErr)
	}
	if !re.IsBlacklisted(key) {
		t.Fatal("message must be blacklisted after conflict")
	}

	// The conflicting chunk must not have overwritten anything usable: a
	// late identical re-send of the first range is also refused.
	late := chunkWire("scn4-c", key.MessageID, "1-10/20", []byte("0123456789"), msrp.FlagComplete)
	if _, err := acceptWire(t, re, key.ConnID, late); !errors.Is(err, msrp.ErrMessageBlacklisted) {
		t.Fatalf("post-conflict chunk must be blacklisted, got %v", err)
	}
}

// TestScenario5_AbortedMessageLateChunkResurrectionBlocked covers the
// terminal blacklist after '#': late '+' and '$' chunks cannot resurrect.
func TestScenario5_AbortedMessageLateChunkResurrectionBlocked(t *testing.T) {
	re, _ := newAuthorizedReassembler(t, msrp.DefaultConfig())
	mid := "scn5-mid"

	before := chunkWire("scn5-1", mid, "1-4/12", []byte("aaaa"), msrp.FlagMore)
	if _, err := acceptWire(t, re, "conn-1", before); err != nil {
		t.Fatal(err)
	}
	abort := frameSpec{
		tid: "scn5-hash", method: "SEND",
		headers: pathHeaders(testToURI, testFromURI, mid, "1-0/12"),
		flag:    msrp.FlagAbort,
	}.wire()
	if _, err := acceptWire(t, re, "conn-1", abort); !errors.Is(err, msrp.ErrMessageAborted) {
		t.Fatalf("abort frame: want ErrMessageAborted, got %v", err)
	}

	for _, wire := range [][]byte{
		chunkWire("scn5-plus", mid, "5-8/12", []byte("bbbb"), msrp.FlagMore),
		chunkWire("scn5-dollar", mid, "9-12/12", []byte("cccc"), msrp.FlagComplete),
	} {
		_, err := acceptWire(t, re, "conn-1", wire)
		if !errors.Is(err, msrp.ErrMessageBlacklisted) {
			t.Fatalf("late chunk resurrected aborted message: %v", err)
		}
	}
	key := msrp.MessageKey{ConnID: "conn-1", ToPath: toSID, FromPath: fromSID, MessageID: mid}
	if !re.IsBlacklisted(key) {
		t.Fatal("aborted key missing from blacklist")
	}
}

// TestScenario6_CrossSessionToPathHijackDefense covers session isolation by
// the (conn, To session, From session, Message-ID) key and the authorization
// check that both path session ids belong to the authenticated pair.
func TestScenario6_CrossSessionToPathHijackDefense(t *testing.T) {
	registry := msrp.NewSessionRegistry()
	if err := registry.Bind(&msrp.ConnectionBinding{
		ConnID: "scn6-conn",
		Local:  msrp.PartyBinding{Principal: "alice@rcs", SessionIDs: []string{fromSID}},
		Remote: msrp.PartyBinding{Principal: "bob@rcs", SessionIDs: []string{toSID}},
	}); err != nil {
		t.Fatal(err)
	}
	re := msrp.NewReassembler(msrp.DefaultConfig())
	re.SetRegistry(registry)

	// Legitimate traffic for the bound pair is accepted.
	okWire := chunkWire("scn6-ok", "scn6-mid", "1-4/4", []byte("ping"), msrp.FlagComplete)
	// chunkWire hardcodes conn-1 paths; the registry binding here uses
	// ConnID "scn6-conn" but the same session ids, so attribute accordingly.
	frame, err := decodeOne(t, okWire)
	if err != nil {
		t.Fatal(err)
	}
	if msg, err := re.Accept("scn6-conn", frame); err != nil || msg == nil {
		t.Fatalf("bound pair frame rejected: msg=%v err=%v", msg, err)
	}

	// Hijack: same connection credentials but To-Path names a session that
	// belongs to a different conversation / relay path.
	hijack := frameSpec{
		tid: "scn6-hijack", method: "SEND",
		headers: pathHeaders(
			"msrp://relay.example:2855/other-conversation-session;tcp",
			testFromURI, "scn6-hijack-mid", "1-4/4"),
		payload: []byte("evil"),
		flag:    msrp.FlagComplete,
	}.wire()
	hijackFrame, err := decodeOne(t, hijack)
	if err != nil {
		t.Fatal(err)
	}
	_, err = re.Accept("scn6-conn", hijackFrame)
	if !errors.Is(err, msrp.ErrPathNotAuthorized) {
		t.Fatalf("To-Path hijack not blocked: %v", err)
	}

	// Cross-connection delivery: a frame replayed on an unbound connection.
	_, err = re.Accept("scn6-rogue-conn", frame)
	if !errors.Is(err, msrp.ErrUnknownConnection) {
		t.Fatalf("unbound connection not blocked: %v", err)
	}

	if re.ActiveCount() != 0 {
		t.Fatalf("hijack traffic must not allocate reassembly state: active=%d", re.ActiveCount())
	}
}
