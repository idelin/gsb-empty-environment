package msrp_test

import (
	"bytes"
	"errors"
	"fmt"
	"testing"

	"formal.local/w03-d628e1f146/msrp"
)

func newAuthorizedReassembler(t *testing.T, cfg msrp.Config) (*msrp.Reassembler, *msrp.SessionRegistry) {
	t.Helper()
	registry := msrp.NewSessionRegistry()
	if err := registry.BindPair("conn-1", []string{fromSID}, []string{toSID}); err != nil {
		t.Fatalf("BindPair: %v", err)
	}
	reassembler := msrp.NewReassembler(cfg)
	reassembler.SetRegistry(registry)
	return reassembler, registry
}

func acceptWire(t *testing.T, re *msrp.Reassembler, connID string, wire []byte) (*msrp.Message, error) {
	t.Helper()
	frame, err := decodeOne(t, wire)
	if err != nil {
		t.Fatalf("decoder rejected fixture frame: %v\nwire=%s", err, wire)
	}
	return re.Accept(connID, frame)
}

func keyFor(messageID string) msrp.MessageKey {
	return msrp.MessageKey{ConnID: "conn-1", ToPath: toSID, FromPath: fromSID, MessageID: messageID}
}

// TestReassembler_OutOfOrderNumericTotal verifies reassembly when chunks
// arrive in shuffled order with a concrete total, including the final '$'
// chunk arriving before the missing middle gap is filled.
func TestReassembler_OutOfOrderNumericTotal(t *testing.T) {
	re, _ := newAuthorizedReassembler(t, msrp.Config{MaxMessageBytes: 1 << 20, MaxConcurrentMessages: 8})
	original := []byte("0123456789ABCDEF") // 16 bytes
	type chunk struct {
		tid  string
		br   string
		data []byte
		flag byte
	}
	chunks := []chunk{
		{"tid-a", "1-4/16", []byte("0123"), msrp.FlagMore},
		{"tid-b", "5-8/16", []byte("4567"), msrp.FlagMore},
		{"tid-c", "9-12/16", []byte("89AB"), msrp.FlagMore},
		{"tid-d", "13-16/16", []byte("CDEF"), msrp.FlagComplete},
	}
	order := []int{1, 0, 3, 2} // 5-8, 1-4, 13-16($), 9-12 (gap filler)

	var completed *msrp.Message
	for _, idx := range order {
		c := chunks[idx]
		wire := chunkWire(c.tid, "mid-ooo", c.br, c.data, c.flag)
		message, err := acceptWire(t, re, "conn-1", wire)
		if err != nil {
			t.Fatalf("Accept chunk %s: %v", c.br, err)
		}
		if message != nil {
			if completed != nil {
				t.Fatal("message completed more than once")
			}
			completed = message
		}
	}
	if completed == nil {
		t.Fatal("message never completed despite full coverage")
	}
	if !bytes.Equal(completed.Data, original) {
		t.Fatalf("reassembled data mismatch:\n got %q\nwant %q", completed.Data, original)
	}
	if completed.Total != 16 || completed.ChunkCount != 4 {
		t.Fatalf("unexpected metadata total=%d chunks=%d", completed.Total, completed.ChunkCount)
	}
	if re.ActiveCount() != 0 {
		t.Fatalf("active buffers after completion = %d", re.ActiveCount())
	}
	if reason, ok := re.TerminalReason(completed.Key); !ok || reason != msrp.TerminalCompleted {
		t.Fatalf("key not marked completed: reason=%q ok=%v", reason, ok)
	}

	// A duplicate late chunk after completion is rejected as finalized.
	late := chunkWire("tid-late", "mid-ooo", "1-4/16", []byte("0123"), msrp.FlagMore)
	_, err := acceptWire(t, re, "conn-1", late)
	if !errors.Is(err, msrp.ErrMessageFinalized) {
		t.Fatalf("late chunk after completion: want ErrMessageFinalized, got %v", err)
	}
}

// TestReassembler_OutOfOrderWildcardTotal verifies total="*" reassembly; the
// final length is taken from the '$' chunk end.
func TestReassembler_OutOfOrderWildcardTotal(t *testing.T) {
	re, _ := newAuthorizedReassembler(t, msrp.Config{MaxMessageBytes: 1 << 20, MaxConcurrentMessages: 8})
	chunks := []struct {
		tid  string
		br   string
		data []byte
		flag byte
	}{
		{"w-a", "1-4/*", []byte("0123"), msrp.FlagMore},
		{"w-b", "5-8/*", []byte("4567"), msrp.FlagMore},
		{"w-c", "9-12/*", []byte("89AB"), msrp.FlagComplete},
	}
	order := []int{1, 2, 0} // middle, final (gap), first fills gap
	var message *msrp.Message
	for _, idx := range order {
		c := chunks[idx]
		wire := chunkWire(c.tid, "mid-star", c.br, c.data, c.flag)
		msg, err := acceptWire(t, re, "conn-1", wire)
		if err != nil {
			t.Fatalf("Accept %s: %v", c.br, err)
		}
		if msg != nil {
			message = msg
		}
	}
	if message == nil {
		t.Fatal("wildcard-total message never completed")
	}
	want := []byte("0123456789AB")
	if !bytes.Equal(message.Data, want) {
		t.Fatalf("wildcard reassembly got %q want %q", message.Data, want)
	}
	if message.Total != 12 {
		t.Fatalf("wildcard final total = %d want 12", message.Total)
	}
}

// TestReassembler_IdenticalOverlapRetransmit ensures identical overlapping
// bytes are accepted (retransmission / duplicate delivery).
func TestReassembler_IdenticalOverlapRetransmit(t *testing.T) {
	re, _ := newAuthorizedReassembler(t, msrp.DefaultConfig())
	chunks := []struct {
		br   string
		data []byte
		flag byte
	}{
		{"1-8/16", []byte("ABCDEFGH"), msrp.FlagMore},
		{"5-12/16", []byte("EFGHIJKL"), msrp.FlagMore}, // overlap 5-8 identical
		{"13-16/16", []byte("MNOP"), msrp.FlagComplete},
	}
	var message *msrp.Message
	for i, c := range chunks {
		wire := chunkWire(fmt.Sprintf("ov-%d", i), "mid-overlap-ok", c.br, c.data, c.flag)
		msg, err := acceptWire(t, re, "conn-1", wire)
		if err != nil {
			t.Fatalf("identical overlap rejected at %s: %v", c.br, err)
		}
		if msg != nil {
			message = msg
		}
	}
	if message == nil || string(message.Data) != "ABCDEFGHIJKLMNOP" {
		t.Fatalf("overlap reassembly wrong: %#v", message)
	}
}

// TestReassembler_OverlapConflictVoidAndBlacklist is scenario 4: any single
// disagreeing byte in an overlap is a tampering attack; the message is
// voided and the key blacklisted so later chunks cannot revive it.
func TestReassembler_OverlapConflictVoidAndBlacklist(t *testing.T) {
	re, _ := newAuthorizedReassembler(t, msrp.DefaultConfig())
	key := keyFor("mid-conflict")

	first := chunkWire("cf-1", key.MessageID, "1-8/16", []byte("ABCDEFGH"), msrp.FlagMore)
	if _, err := acceptWire(t, re, "conn-1", first); err != nil {
		t.Fatalf("first chunk: %v", err)
	}

	// Overlap [5,8]: incoming local bytes 0..3 are "WXYZ" vs stored "EFGH".
	conflicting := chunkWire("cf-2", key.MessageID, "5-12/16", []byte("WXYZIJKL"), msrp.FlagMore)
	_, err := acceptWire(t, re, "conn-1", conflicting)
	var conflict *msrp.ConflictError
	if !errors.As(err, &conflict) {
		t.Fatalf("expected *ConflictError, got %T: %v", err, err)
	}
	if !errors.Is(err, msrp.ErrTamperConflict) {
		t.Fatalf("conflict error must wrap ErrTamperConflict: %v", err)
	}
	if conflict.Offset != 5 || conflict.Existing != 'E' || conflict.Incoming != 'W' {
		t.Fatalf("unexpected conflict location/bytes: %+v", conflict)
	}
	if !re.IsBlacklisted(key) {
		t.Fatal("conflicted message key was not blacklisted")
	}
	if re.ActiveCount() != 0 {
		t.Fatalf("conflicted buffer retained, active=%d", re.ActiveCount())
	}

	// Late chunks (including the final '$') must be rejected, never revive.
	lateFinal := chunkWire("cf-3", key.MessageID, "13-16/16", []byte("MNOP"), msrp.FlagComplete)
	if _, err := acceptWire(t, re, "conn-1", lateFinal); !errors.Is(err, msrp.ErrMessageBlacklisted) {
		t.Fatalf("late '$' after conflict: want ErrMessageBlacklisted, got %v", err)
	}
	lateMore := chunkWire("cf-4", key.MessageID, "1-8/16", []byte("ABCDEFGH"), msrp.FlagMore)
	if _, err := acceptWire(t, re, "conn-1", lateMore); !errors.Is(err, msrp.ErrMessageBlacklisted) {
		t.Fatalf("late '+' after conflict: want ErrMessageBlacklisted, got %v", err)
	}

	keys := re.BlacklistedKeys()
	found := false
	for _, k := range keys {
		if k == key {
			found = true
		}
	}
	if !found {
		t.Fatalf("BlacklistedKeys snapshot missing key: %v", keys)
	}
}

// TestReassembler_AbortBlacklistNoResurrection is scenario 5: '#' enters
// the terminal blacklist and any later '+'/'$' chunk is refused.
func TestReassembler_AbortBlacklistNoResurrection(t *testing.T) {
	re, _ := newAuthorizedReassembler(t, msrp.DefaultConfig())
	key := keyFor("mid-abort")

	first := chunkWire("ab-1", key.MessageID, "1-4/16", []byte("0123"), msrp.FlagMore)
	if _, err := acceptWire(t, re, "conn-1", first); err != nil {
		t.Fatalf("first chunk: %v", err)
	}

	abortWire := frameSpec{
		tid:     "ab-hash",
		method:  "SEND",
		headers: pathHeaders(testToURI, testFromURI, key.MessageID, "1-0/16"),
		payload: nil,
		flag:    msrp.FlagAbort,
	}.wire()
	_, err := acceptWire(t, re, "conn-1", abortWire)
	var abortErr *msrp.AbortError
	if !errors.As(err, &abortErr) || !errors.Is(err, msrp.ErrMessageAborted) {
		t.Fatalf("expected *AbortError wrapping ErrMessageAborted, got %v", err)
	}
	if !re.IsBlacklisted(key) {
		t.Fatal("aborted key not blacklisted")
	}
	if reason, _ := re.TerminalReason(key); reason != msrp.TerminalAborted {
		t.Fatalf("terminal reason=%q want aborted", reason)
	}

	for _, late := range []struct {
		name string
		wire []byte
	}{
		{"late plus", chunkWire("ab-lp", key.MessageID, "5-8/16", []byte("4567"), msrp.FlagMore)},
		{"late dollar", chunkWire("ab-ld", key.MessageID, "9-16/16", []byte("89ABCDEF"), msrp.FlagComplete)},
		{"late retransmit first", chunkWire("ab-lr", key.MessageID, "1-4/16", []byte("0123"), msrp.FlagComplete)},
	} {
		t.Run(late.name, func(t *testing.T) {
			_, err := acceptWire(t, re, "conn-1", late.wire)
			if !errors.Is(err, msrp.ErrMessageBlacklisted) {
				t.Fatalf("late chunk after abort: want ErrMessageBlacklisted, got %v", err)
			}
		})
	}

	// An abort arriving before any chunk also poisons the key.
	earlyKey := keyFor("mid-abort-early")
	earlyAbort := frameSpec{
		tid:     "ab-early",
		method:  "SEND",
		headers: pathHeaders(testToURI, testFromURI, earlyKey.MessageID, ""),
		payload: nil,
		flag:    msrp.FlagAbort,
	}.wire()
	if _, err := acceptWire(t, re, "conn-1", earlyAbort); !errors.Is(err, msrp.ErrMessageAborted) {
		t.Fatalf("early abort: %v", err)
	}
	revive := chunkWire("ab-revive", earlyKey.MessageID, "1-4/4", []byte("data"), msrp.FlagComplete)
	if _, err := acceptWire(t, re, "conn-1", revive); !errors.Is(err, msrp.ErrMessageBlacklisted) {
		t.Fatalf("abort-before-chunk revival attempt: want blacklist, got %v", err)
	}
}

// TestRegistry_CrossSessionToPathHijack is scenario 6: path session ids must
// be bound to the authenticated parties of the connection. A frame aimed at
// an unregistered To-Path session (relay path hijack / cross-session delivery)
// is rejected before any buffer is created.
func TestRegistry_CrossSessionToPathHijack(t *testing.T) {
	registry := msrp.NewSessionRegistry()
	if err := registry.BindPair("conn-1", []string{fromSID}, []string{toSID}); err != nil {
		t.Fatal(err)
	}
	re := msrp.NewReassembler(msrp.DefaultConfig())
	re.SetRegistry(registry)

	// Legitimate frame on the bound pair completes atomically.
	legit := chunkWire("hj-ok", "mid-hijack-ok", "1-2/2", []byte("hi"), msrp.FlagComplete)
	msg, err := acceptWire(t, re, "conn-1", legit)
	if err != nil || msg == nil {
		t.Fatalf("legit frame should pass: msg=%v err=%v", msg, err)
	}

	// Attack 1: To-Path points at a session not bound to this connection.
	hijackTo := frameSpec{
		tid:     "hj-to",
		method:  "SEND",
		headers: pathHeaders(evilToURI, testFromURI, "mid-hijack-to", "1-2/2"),
		payload: []byte("xx"),
		flag:    msrp.FlagComplete,
	}.wire()
	_, err = acceptWire(t, re, "conn-1", hijackTo)
	var authErr *msrp.AuthError
	if !errors.As(err, &authErr) {
		t.Fatalf("To-Path hijack: expected *AuthError, got %T: %v", err, err)
	}
	if !errors.Is(err, msrp.ErrPathNotAuthorized) {
		t.Fatalf("To-Path hijack must wrap ErrPathNotAuthorized: %v", err)
	}

	// Attack 2: spoofed From-Path (another authenticated client's session).
	spoofFrom := frameSpec{
		tid:    "hj-from",
		method: "SEND",
		headers: pathHeaders(testToURI,
			"msrp://attacker.example:9000/mallory-session;tcp", "mid-hijack-from", "1-2/2"),
		payload: []byte("yy"),
		flag:    msrp.FlagComplete,
	}.wire()
	if _, err := acceptWire(t, re, "conn-1", spoofFrom); !errors.Is(err, msrp.ErrPathNotAuthorized) {
		t.Fatalf("spoofed From-Path: want ErrPathNotAuthorized, got %v", err)
	}

	// Attack 3: frame on an unknown / unauthenticated connection id.
	if _, err := acceptWire(t, re, "conn-attacker", legit); !errors.Is(err, msrp.ErrUnknownConnection) {
		t.Fatalf("unknown connection: want ErrUnknownConnection, got %v", err)
	}

	if re.ActiveCount() != 0 {
		t.Fatalf("hijack attempts must not create buffers, active=%d", re.ActiveCount())
	}

	// Direct registry checks.
	if err := registry.VerifyPaths("conn-1", toSID, fromSID); err != nil {
		t.Fatalf("bound pair should verify: %v", err)
	}
	if err := registry.VerifyPaths("conn-1", evilToSID, fromSID); !errors.Is(err, msrp.ErrPathNotAuthorized) {
		t.Fatalf("unbound To session should fail: %v", err)
	}
	if registry.ConnectionCount() != 1 {
		t.Fatalf("connection count=%d", registry.ConnectionCount())
	}
}

// TestReassembler_QuotaEnforcement covers both total forms and the
// concurrent unfinished-message cap.
func TestReassembler_QuotaAndConcurrencyLimits(t *testing.T) {
	re, _ := newAuthorizedReassembler(t, msrp.Config{
		MaxMessageBytes:       16,
		MaxConcurrentMessages: 2,
	})

	// Numeric total above quota -> terminal quota rejection.
	bigTotal := chunkWire("q-1", "mid-quota-total", "1-3/100", []byte("abc"), msrp.FlagMore)
	if _, err := acceptWire(t, re, "conn-1", bigTotal); !errors.Is(err, msrp.ErrQuotaExceeded) {
		t.Fatalf("numeric total quota: %v", err)
	}
	if !re.IsBlacklisted(keyFor("mid-quota-total")) {
		t.Fatal("quota-exceeded key should be terminal blacklisted")
	}

	// Wildcard total with a large declared end -> quota rejection.
	bigStar := chunkWire("q-2", "mid-quota-star", "1-20/*", bytes.Repeat([]byte("x"), 20), msrp.FlagMore)
	if _, err := acceptWire(t, re, "conn-1", bigStar); !errors.Is(err, msrp.ErrQuotaExceeded) {
		t.Fatalf("wildcard end quota: %v", err)
	}

	// Concurrency cap: two active messages fill the slot.
	c1 := chunkWire("c-1", "mid-conc-1", "1-2/10", []byte("ab"), msrp.FlagMore)
	c2 := chunkWire("c-2", "mid-conc-2", "1-2/10", []byte("cd"), msrp.FlagMore)
	c3 := chunkWire("c-3", "mid-conc-3", "1-2/10", []byte("ef"), msrp.FlagMore)
	if _, err := acceptWire(t, re, "conn-1", c1); err != nil {
		t.Fatal(err)
	}
	if _, err := acceptWire(t, re, "conn-1", c2); err != nil {
		t.Fatal(err)
	}
	if _, err := acceptWire(t, re, "conn-1", c3); !errors.Is(err, msrp.ErrTooManyMessages) {
		t.Fatalf("concurrency cap: want ErrTooManyMessages, got %v", err)
	}

	// Completing c1 frees a slot; c3 can then be admitted.
	c1Done := chunkWire("c-1d", "mid-conc-1", "3-10/10", []byte("cdefghij"), msrp.FlagComplete)
	msg, err := acceptWire(t, re, "conn-1", c1Done)
	if err != nil || msg == nil || string(msg.Data) != "abcdefghij" {
		t.Fatalf("complete c1: msg=%v err=%v", msg, err)
	}
	if _, err := acceptWire(t, re, "conn-1", c3); err != nil {
		t.Fatalf("slot should be freed after completion: %v", err)
	}
}

// TestRelay_EndToEndMultiplexedStream drives Decoder -> Registry ->
// Reassembler through the exported Relay on a shuffled chunk stream and
// verifies the content-review callback receives the exact original bytes.
func TestRelay_EndToEndMultiplexedStream(t *testing.T) {
	registry := msrp.NewSessionRegistry()
	if err := registry.BindPair("conn-gw", []string{fromSID}, []string{toSID}); err != nil {
		t.Fatal(err)
	}
	relay := msrp.NewRelay(registry, msrp.DefaultOptions(), msrp.Config{
		MaxMessageBytes:       1 << 20,
		MaxConcurrentMessages: 16,
	})

	var terminalEvents []error
	relay.OnTerminal = func(connID string, frame *msrp.Frame, err error) {
		terminalEvents = append(terminalEvents, err)
	}

	original := bytes.Repeat([]byte("RCS-FILE-BLOCK-"), 12) // 192 bytes
	const chunkSize = 16
	var chunks []struct {
		br   string
		data []byte
		flag byte
	}
	for start := 0; start < len(original); start += chunkSize {
		end := start + chunkSize
		if end > len(original) {
			end = len(original)
		}
		data := original[start:end]
		flag := byte(msrp.FlagMore)
		if end == len(original) {
			flag = msrp.FlagComplete
		}
		chunks = append(chunks, struct {
			br   string
			data []byte
			flag byte
		}{fmt.Sprintf("%d-%d/%d", start+1, end, len(original)), data, flag})
	}

	// Deterministic shuffle (reverse order) to exercise out-of-order handling.
	var stream bytes.Buffer
	for i := len(chunks) - 1; i >= 0; i-- {
		c := chunks[i]
		stream.Write(chunkWire(fmt.Sprintf("gw-tid-%d", i), "mid-gw-file", c.br, c.data, c.flag))
	}

	var reviewed [][]byte
	report, err := relay.ProcessStream("conn-gw", &stream, func(message *msrp.Message) error {
		reviewed = append(reviewed, append([]byte(nil), message.Data...))
		return nil
	})
	if err != nil {
		t.Fatalf("ProcessStream: %v", err)
	}
	if report.Frames != len(chunks) || report.Messages != 1 || report.TerminalEvents != 0 {
		t.Fatalf("report=%+v", report)
	}
	if len(terminalEvents) != 0 {
		t.Fatalf("unexpected terminal events: %v", terminalEvents)
	}
	if len(reviewed) != 1 || !bytes.Equal(reviewed[0], original) {
		t.Fatalf("review callback got %d messages, match=%v", len(reviewed), len(reviewed) == 1 && bytes.Equal(reviewed[0], original))
	}
}

// TestRelay_SmuggleViolationAbortsStream verifies the gateway surfaces a
// decoder Violation as a fatal stream error.
func TestRelay_SmuggleViolationAbortsStream(t *testing.T) {
	registry := msrp.NewSessionRegistry()
	if err := registry.BindPair("conn-gw2", []string{fromSID}, []string{toSID}); err != nil {
		t.Fatal(err)
	}
	relay := msrp.NewRelay(registry, msrp.DefaultOptions(), msrp.DefaultConfig())
	attack := mismatchSmuggleStream(t)
	report, err := relay.ProcessStream("conn-gw2", bytes.NewReader(attack), nil)
	if err == nil {
		t.Fatalf("expected fatal smuggle violation, report=%+v", report)
	}
	var violation *msrp.Violation
	if !errors.As(err, &violation) || violation.Code != msrp.CodeRangeMismatch {
		t.Fatalf("expected CodeRangeMismatch violation, got %v", err)
	}
}
