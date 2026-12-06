package tftpsec

import (
	"bytes"
	"strings"
	"testing"
	"time"
)

func TestEngineReadPlainTransfer(t *testing.T) {
	fs := newMemFS()
	content := patternedBytes(3200, 'F')
	fs.addFile("firmware.bin", content)
	e := newTestEngine(t, fs, testPolicy())
	p := testPeer("10.0.0.1", 40001)

	replies := handlePacket(t, e, p, &Packet{Opcode: OpRRQ, Filename: "firmware.bin", Mode: ModeOctet})
	first := requireDataReply(t, replies)
	if first.Block != 1 || len(first.Data) != 512 {
		t.Fatalf("first DATA block=%d len=%d", first.Block, len(first.Data))
	}

	var assembled []byte
	assembled = append(assembled, first.Data...)
	last := first
	expectedBlock := uint16(2)
	for {
		acks := handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: last.Block})
		if len(acks) == 0 {
			break
		}
		d := requireDataReply(t, acks)
		if d.Block != expectedBlock {
			t.Fatalf("block sequence = %d, want %d", d.Block, expectedBlock)
		}
		if len(d.Data) > 512 {
			t.Fatalf("block %d payload %d exceeds 512", d.Block, len(d.Data))
		}
		assembled = append(assembled, d.Data...)
		last = d
		expectedBlock++
	}
	if !bytes.Equal(assembled, content) {
		t.Fatalf("assembled %d bytes != content %d", len(assembled), len(content))
	}
	if last.Block != 7 || len(last.Data) != 128 {
		t.Fatalf("last block=%d len=%d, want 7/128", last.Block, len(last.Data))
	}

	m := e.Metrics()
	if m.Requests != 1 || m.TransfersCompleted != 1 {
		t.Errorf("metrics: requests=%d completed=%d", m.Requests, m.TransfersCompleted)
	}
	if m.BytesReceived != 0 {
		t.Errorf("read transfer counted received bytes: %d", m.BytesReceived)
	}
	if m.BytesSent < int64(len(content)) {
		t.Errorf("BytesSent=%d < content %d", m.BytesSent, len(content))
	}
}

func TestEngineReadOptionNegotiationWindow(t *testing.T) {
	fs := newMemFS()
	content := patternedBytes(5000, 'W')
	fs.addFile("fw.img", content)
	e := newTestEngine(t, fs, testPolicy())
	p := testPeer("10.0.0.2", 40002)

	rps := handlePacket(t, e, p, &Packet{
		Opcode:   OpRRQ,
		Filename: "fw.img",
		Mode:     ModeOctet,
		Options: []Option{
			{Key: "blksize", Value: "1024"},
			{Key: "windowsize", Value: "4"},
			{Key: "timeout", Value: "10"},
			{Key: "tsize", Value: "0"},
		},
	})
	if len(rps) != 1 || rps[0].Opcode != OpOACK {
		t.Fatalf("expected OACK, got %+v", rps)
	}
	om := optionMap(rps[0])
	if om["blksize"] != "1024" || om["windowsize"] != "4" || om["timeout"] != "10" || om["tsize"] != "5000" {
		t.Fatalf("OACK options wrong: %v", om)
	}

	// ACK block 0 confirms OACK; server bursts a full window of 4 blocks.
	burst := handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 0})
	if len(burst) != 4 {
		t.Fatalf("window burst = %d DATA packets, want 4: %+v", len(burst), burst)
	}
	var assembled []byte
	for i, d := range burst {
		if d.Opcode != OpDATA || d.Block != uint16(i+1) || len(d.Data) != 1024 {
			t.Fatalf("burst[%d] = opcode %s block %d len %d", i, OpcodeName(d.Opcode), d.Block, len(d.Data))
		}
		assembled = append(assembled, d.Data...)
	}

	// Cumulative ACK for block 2 advances the window without re-sending
	// blocks 3/4; only the next block (5, final short) is emitted.
	next := handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 2})
	d := requireDataReply(t, next)
	if d.Block != 5 || len(d.Data) != 904 {
		t.Fatalf("after cumulative ACK2 got block=%d len=%d, want 5/904", d.Block, len(d.Data))
	}
	assembled = append(assembled, d.Data...)

	// Cumulative final ACK completes the transfer with no reply.
	done := handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 5})
	if len(done) != 0 {
		t.Fatalf("final ACK should produce no reply, got %+v", done)
	}
	if !bytes.Equal(assembled, content) {
		t.Fatalf("windowed assembly mismatch: %d vs %d", len(assembled), len(content))
	}
	if m := e.Metrics(); m.TransfersCompleted != 1 || m.DuplicateACKs != 0 {
		t.Errorf("metrics completed=%d dupACK=%d", m.TransfersCompleted, m.DuplicateACKs)
	}
}

func TestEngineWritePlainTransfer(t *testing.T) {
	fs := newMemFS()
	e := newTestEngine(t, fs, testPolicy())
	p := testPeer("10.0.0.3", 40003)
	content := patternedBytes(2500, 'W')

	rps := handlePacket(t, e, p, &Packet{Opcode: OpWRQ, Filename: "upload.bin", Mode: ModeOctet})
	if len(rps) != 1 || rps[0].Opcode != OpACK || rps[0].Block != 0 {
		t.Fatalf("WRQ should be answered with ACK0, got %+v", rps)
	}

	const bs = 512
	var sent uint64
	for off := 0; off < len(content); off += bs {
		end := off + bs
		if end > len(content) {
			end = len(content)
		}
		sent++
		rps = handlePacket(t, e, p, &Packet{
			Opcode: OpDATA, Block: uint16(sent), Data: content[off:end],
		})
		if len(rps) != 1 || rps[0].Opcode != OpACK || rps[0].Block != uint16(sent) {
			t.Fatalf("DATA block %d -> replies %+v", sent, rps)
		}
	}
	if got := fs.writtenBytes("upload.bin"); !bytes.Equal(got, content) {
		t.Fatalf("stored %d bytes, want %d", len(got), len(content))
	}
	m := e.Metrics()
	if m.TransfersCompleted != 1 || m.BytesReceived != int64(len(content)) {
		t.Errorf("metrics completed=%d recv=%d", m.TransfersCompleted, m.BytesReceived)
	}
}

func TestEngineWriteExactBlockMultipleTerminator(t *testing.T) {
	fs := newMemFS()
	e := newTestEngine(t, fs, testPolicy())
	p := testPeer("10.0.0.4", 40004)
	content := make([]byte, 1024)
	for i := range content {
		content[i] = byte(i)
	}

	rps := handlePacket(t, e, p, &Packet{Opcode: OpWRQ, Filename: "exact.bin", Mode: ModeOctet})
	if len(rps) != 1 || rps[0].Opcode != OpACK || rps[0].Block != 0 {
		t.Fatalf("WRQ reply = %+v", rps)
	}
	for block := uint16(1); block <= 2; block++ {
		off := int(block-1) * 512
		rps = handlePacket(t, e, p, &Packet{Opcode: OpDATA, Block: block, Data: content[off : off+512]})
		if len(rps) != 1 || rps[0].Opcode != OpACK || rps[0].Block != block {
			t.Fatalf("DATA %d -> %+v", block, rps)
		}
	}
	// Exact multiple of 512 requires a zero-length terminator block 3.
	rps = handlePacket(t, e, p, &Packet{Opcode: OpDATA, Block: 3, Data: []byte{}})
	if len(rps) != 1 || rps[0].Opcode != OpACK || rps[0].Block != 3 {
		t.Fatalf("terminator DATA -> %+v", rps)
	}
	if got := fs.writtenBytes("exact.bin"); !bytes.Equal(got, content) {
		t.Fatalf("stored content mismatch len=%d", len(got))
	}
}

func TestEngineWriteWithOptionsAndTsize(t *testing.T) {
	fs := newMemFS()
	e := newTestEngine(t, fs, testPolicy())
	p := testPeer("10.0.0.5", 40005)
	content := patternedBytes(2500, 'O')

	rps := handlePacket(t, e, p, &Packet{
		Opcode:   OpWRQ,
		Filename: "opt.bin",
		Mode:     ModeOctet,
		Options: []Option{
			{Key: "blksize", Value: "1024"},
			{Key: "tsize", Value: "2500"},
			{Key: "windowsize", Value: "2"},
			{Key: "timeout", Value: "5"},
		},
	})
	if len(rps) != 1 || rps[0].Opcode != OpOACK {
		t.Fatalf("expected OACK, got %+v", rps)
	}
	om := optionMap(rps[0])
	if om["blksize"] != "1024" || om["tsize"] != "2500" || om["windowsize"] != "2" {
		t.Fatalf("OACK = %v", om)
	}

	// ACK0 confirms options; server waits for DATA (no extra reply).
	if rps = handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 0}); len(rps) != 0 {
		t.Fatalf("ACK0 after write OACK should be silent, got %+v", rps)
	}

	chunks := [][]byte{content[0:1024], content[1024:2048], content[2048:2500]}
	for i, chunk := range chunks {
		block := uint16(i + 1)
		rps = handlePacket(t, e, p, &Packet{Opcode: OpDATA, Block: block, Data: chunk})
		if len(rps) != 1 || rps[0].Opcode != OpACK || rps[0].Block != block {
			t.Fatalf("DATA block %d -> %+v", block, rps)
		}
	}
	if got := fs.writtenBytes("opt.bin"); !bytes.Equal(got, content) {
		t.Fatalf("write content mismatch: %d vs %d", len(got), len(content))
	}
}

func TestEnginePathTraversalBlocked(t *testing.T) {
	fs := newMemFS()
	fs.addFile("dir/fw.bin", []byte("ok"))
	e := newTestEngine(t, fs, testPolicy())
	p := testPeer("10.0.0.6", 40006)

	attacks := []string{
		"../etc/passwd",
		"../../etc/passwd",
		"a/../../etc/passwd",
		"/etc/passwd",
		`..\..\windows\system32\config\sam`,
		`firmware\..\secret`,
		"fw\x01.bin",
		"a/../..",
	}
	for _, name := range attacks {
		rps := handlePacket(t, e, p, &Packet{Opcode: OpRRQ, Filename: name, Mode: ModeOctet})
		requireErrorReply(t, rps, ErrCodeAccessViolation)
	}

	// Empty filename is preserved by the codec as an empty C-string field but
	// must be rejected by the engine path policy.
	emptyRaw := []byte{0x00, byte(OpRRQ), 0x00}
	emptyRaw = append(emptyRaw, ModeOctet...)
	emptyRaw = append(emptyRaw, 0x00)
	rps := handleRaw(t, e, p, emptyRaw)
	requireErrorReply(t, rps, ErrCodeAccessViolation)

	if len(fs.openReadCalls) != 0 {
		t.Fatalf("storage OpenRead invoked for traversal attempts: %v", fs.openReadCalls)
	}
	if m := e.Metrics(); m.PathRejections != int64(len(attacks)+1) {
		t.Errorf("PathRejections = %d, want %d", m.PathRejections, len(attacks)+1)
	}

	// Benign normalized subpath (dot segments / collapsed slashes) still works.
	rps = handlePacket(t, e, p, &Packet{Opcode: OpRRQ, Filename: "dir/./fw.bin", Mode: ModeOctet})
	d := requireDataReply(t, rps)
	if string(d.Data) != "ok" {
		t.Fatalf("normalized legitimate read data = %q", d.Data)
	}
}

func TestEngineDuplicateOptionSmugglingBlocked(t *testing.T) {
	fs := newMemFS()
	e := newTestEngine(t, fs, testPolicy())
	p := testPeer("10.0.0.7", 40007)

	smuggles := [][]Option{
		{{Key: "blksize", Value: "1024"}, {Key: "blksize", Value: "65464"}},
		{{Key: "BlkSize", Value: "1024"}, {Key: "BLKSIZE", Value: "65464"}},
		{{Key: "windowsize", Value: "1"}, {Key: "Windowsize", Value: "64"}},
		{{Key: "tsize", Value: "1"}, {Key: "TSIZE", Value: "999999999"}},
	}
	for _, opts := range smuggles {
		rps := handlePacket(t, e, p, &Packet{Opcode: OpRRQ, Filename: "f.bin", Mode: ModeOctet, Options: opts})
		ep := requireErrorReply(t, rps, ErrCodeBadOption)
		if strings.Contains(ep.ErrMessage, "tftpsec:") {
			t.Errorf("wire ERROR message leaks internal prefix: %q", ep.ErrMessage)
		}
	}
	if e.SessionCount() != 0 {
		t.Errorf("smuggled requests must not create sessions, count=%d", e.SessionCount())
	}
	if m := e.Metrics(); m.OptionRejections != int64(len(smuggles)) {
		t.Errorf("OptionRejections = %d want %d", m.OptionRejections, len(smuggles))
	}
}

func TestEngineAmplificationLimit(t *testing.T) {
	fs := newMemFS()
	fs.addFile("big.bin", patternedBytes(100000, 'B'))
	p := testPeer("10.0.0.8", 40008)

	// Tight ratio: a negotiated 65464-byte DATA triggered by a 4-byte ACK is
	// ~16k x amplification and must be cut off.
	pol := testPolicy()
	pol.MaxAmplifyRatio = 8
	e := newTestEngine(t, fs, pol)

	rps := handlePacket(t, e, p, &Packet{
		Opcode:   OpRRQ,
		Filename: "big.bin",
		Mode:     ModeOctet,
		Options:  []Option{{Key: "blksize", Value: "65464"}},
	})
	if len(rps) != 1 || rps[0].Opcode != OpOACK {
		t.Fatalf("expected OACK before data phase, got %+v", rps)
	}
	rps = handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 0})
	requireErrorReply(t, rps, ErrCodeIllegalOperation)
	if m := e.Metrics(); m.AmplificationBlocks != 1 {
		t.Errorf("AmplificationBlocks = %d, want 1", m.AmplificationBlocks)
	}

	// Same negotiation with a permissive ratio delivers the full block.
	e2 := newTestEngine(t, fs, testPolicy())
	p2 := testPeer("10.0.0.9", 40009)
	rps = handlePacket(t, e2, p2, &Packet{
		Opcode:   OpRRQ,
		Filename: "big.bin",
		Mode:     ModeOctet,
		Options:  []Option{{Key: "blksize", Value: "65464"}},
	})
	if rps[0].Opcode != OpOACK {
		t.Fatalf("expected OACK, got %+v", rps)
	}
	rps = handlePacket(t, e2, p2, &Packet{Opcode: OpACK, Block: 0})
	d := requireDataReply(t, rps)
	if d.Block != 1 || len(d.Data) != HardMaxBlkSize {
		t.Fatalf("big DATA block=%d len=%d", d.Block, len(d.Data))
	}

	// Request-stage guard: tiny ratio on a plain RRQ blocks the 512-byte DATA.
	fs2 := newMemFS()
	fs2.addFile("plain.bin", patternedBytes(100, 'P'))
	polTight := DefaultPolicy()
	polTight.MaxAmplifyRatio = 1
	e3 := newTestEngine(t, fs2, polTight)
	p3 := testPeer("10.0.0.10", 40010)
	rps = handlePacket(t, e3, p3, &Packet{Opcode: OpRRQ, Filename: "plain.bin", Mode: ModeOctet})
	requireErrorReply(t, rps, ErrCodeIllegalOperation)
	if m := e3.Metrics(); m.AmplificationBlocks != 1 {
		t.Errorf("request-stage AmplificationBlocks = %d", m.AmplificationBlocks)
	}
}

func TestEngineCrossTIDHijackRejected(t *testing.T) {
	fs := newMemFS()
	fs.addFile("victim.bin", patternedBytes(2000, 'V'))
	e := newTestEngine(t, fs, testPolicy())

	alice := testPeer("10.0.0.1", 50001)
	attacker := testPeer("10.0.0.2", 50002)

	// Alice starts a read transfer and receives DATA block 1.
	rps := handlePacket(t, e, alice, &Packet{Opcode: OpRRQ, Filename: "victim.bin", Mode: ModeOctet})
	d1 := requireDataReply(t, rps)
	if d1.Block != 1 {
		t.Fatalf("alice first block = %d", d1.Block)
	}

	// Attacker sends ACK for the victim's block from an unbound endpoint.
	rps = handlePacket(t, e, attacker, &Packet{Opcode: OpACK, Block: 1})
	requireErrorReply(t, rps, ErrCodeUnknownTID)
	if m := e.Metrics(); m.UnknownTID != 1 {
		t.Errorf("UnknownTID = %d want 1", m.UnknownTID)
	}

	// Alice's session is untouched: her ACK1 advances to DATA block 2.
	rps = handlePacket(t, e, alice, &Packet{Opcode: OpACK, Block: 1})
	d2 := requireDataReply(t, rps)
	if d2.Block != 2 {
		t.Fatalf("alice session disturbed: got block %d, want 2", d2.Block)
	}

	// Write-side hijack: Bob owns a WRQ; Mallory injects DATA from another port.
	bob := testPeer("10.0.0.3", 50003)
	mallory := testPeer("10.0.0.4", 50004)
	rps = handlePacket(t, e, bob, &Packet{Opcode: OpWRQ, Filename: "bob.bin", Mode: ModeOctet})
	if len(rps) != 1 || rps[0].Opcode != OpACK || rps[0].Block != 0 {
		t.Fatalf("Bob WRQ -> %+v", rps)
	}
	rps = handlePacket(t, e, mallory, &Packet{Opcode: OpDATA, Block: 1, Data: []byte("pwned")})
	requireErrorReply(t, rps, ErrCodeUnknownTID)

	// Bob's legitimate first DATA is accepted and stored.
	payload := []byte("legitimate-firmware-payload")
	rps = handlePacket(t, e, bob, &Packet{Opcode: OpDATA, Block: 1, Data: payload})
	if len(rps) != 1 || rps[0].Opcode != OpACK || rps[0].Block != 1 {
		t.Fatalf("Bob DATA -> %+v", rps)
	}
	if got := fs.writtenBytes("bob.bin"); !bytes.Equal(got, payload) {
		t.Fatalf("Bob file = %q, want %q (hijack data must not be written)", got, payload)
	}
}

func TestEngineDuplicateACKFloodSuppressed(t *testing.T) {
	fs := newMemFS()
	fs.addFile("flood.bin", patternedBytes(2000, 'D'))
	e := newTestEngine(t, fs, testPolicy())
	p := testPeer("10.0.0.11", 50011)

	rps := handlePacket(t, e, p, &Packet{Opcode: OpRRQ, Filename: "flood.bin", Mode: ModeOctet})
	if requireDataReply(t, rps).Block != 1 {
		t.Fatal("expected DATA1")
	}
	// The legitimate ACK1 advances to DATA2.
	rps = handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 1})
	if requireDataReply(t, rps).Block != 2 {
		t.Fatal("expected DATA2 after ACK1")
	}

	// Flood 100 duplicate ACK1s: zero replies, no retransmission burst.
	for i := 0; i < 100; i++ {
		replies := handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 1})
		if len(replies) != 0 {
			t.Fatalf("duplicate ACK %d produced %d replies", i, len(replies))
		}
	}
	if m := e.Metrics(); m.DuplicateACKs != 100 {
		t.Errorf("DuplicateACKs = %d want 100", m.DuplicateACKs)
	}

	// State machine still advances normally.
	rps = handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 2})
	if d := requireDataReply(t, rps); d.Block != 3 {
		t.Fatalf("after flood ACK2 -> block %d want 3", d.Block)
	}
	rps = handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 3})
	if d := requireDataReply(t, rps); d.Block != 4 || len(d.Data) != 464 {
		t.Fatalf("ACK3 -> block=%d len=%d want 4/464", d.Block, len(d.Data))
	}
	rps = handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 4})
	if len(rps) != 0 {
		t.Fatalf("final ACK should complete silently, got %+v", rps)
	}

	// Post-completion duplicate ACK flood remains suppressed.
	for i := 0; i < 20; i++ {
		if replies := handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 4}); len(replies) != 0 {
			t.Fatalf("post-completion duplicate ACK %d produced replies", i)
		}
	}
	if m := e.Metrics(); m.DuplicateACKs != 120 || m.TransfersCompleted != 1 {
		t.Errorf("metrics dup=%d completed=%d", m.DuplicateACKs, m.TransfersCompleted)
	}
}

func TestEngineWriteQuotaEnforcement(t *testing.T) {
	// Forged tsize above policy quota is rejected at request admission.
	fs := newMemFS()
	pol := testPolicy()
	pol.MaxWriteBytes = 16
	e := newTestEngine(t, fs, pol)
	p := testPeer("10.0.0.12", 50012)
	rps := handlePacket(t, e, p, &Packet{
		Opcode: OpWRQ, Filename: "big.bin", Mode: ModeOctet,
		Options: []Option{{Key: "tsize", Value: "9999"}},
	})
	requireErrorReply(t, rps, ErrCodeDiskFull)
	if len(fs.writes) != 0 {
		t.Fatal("OpenWrite must not be called for forged tsize")
	}

	// Observed bytes beyond quota abort mid-transfer.
	fs2 := newMemFS()
	e2 := newTestEngine(t, fs2, pol)
	p2 := testPeer("10.0.0.13", 50013)
	rps = handlePacket(t, e2, p2, &Packet{Opcode: OpWRQ, Filename: "q.bin", Mode: ModeOctet})
	if rps[0].Opcode != OpACK {
		t.Fatalf("WRQ -> %+v", rps)
	}
	rps = handlePacket(t, e2, p2, &Packet{Opcode: OpDATA, Block: 1, Data: make([]byte, 20)})
	requireErrorReply(t, rps, ErrCodeDiskFull)
	if m := e2.Metrics(); m.QuotaRejections != 1 {
		t.Errorf("QuotaRejections = %d want 1", m.QuotaRejections)
	}

	// Declared tsize smaller than actual payload is forgery and is blocked.
	fs3 := newMemFS()
	pol3 := testPolicy()
	pol3.MaxWriteBytes = 1 << 20
	e3 := newTestEngine(t, fs3, pol3)
	p3 := testPeer("10.0.0.14", 50014)
	rps = handlePacket(t, e3, p3, &Packet{
		Opcode: OpWRQ, Filename: "forge.bin", Mode: ModeOctet,
		Options: []Option{{Key: "tsize", Value: "10"}},
	})
	if rps[0].Opcode != OpOACK {
		t.Fatalf("WRQ tsize negotiation -> %+v", rps)
	}
	_ = handlePacket(t, e3, p3, &Packet{Opcode: OpACK, Block: 0})
	rps = handlePacket(t, e3, p3, &Packet{Opcode: OpDATA, Block: 1, Data: make([]byte, 20)})
	requireErrorReply(t, rps, ErrCodeDiskFull)
}

func TestMapWireToSeqWrap(t *testing.T) {
	cases := []struct {
		wire uint16
		ref  uint64
		want uint64
	}{
		{1, 1, 1},
		{512, 512, 512},
		{65535, 65535, 65535},
		{0, 65536, 65536},
		{0, 65535, 65536},
		{65535, 65536, 65535}, // duplicate ACK for pre-wrap block
		{1, 65537, 65537},     // next cycle block 1
	}
	for _, c := range cases {
		if got := mapWireToSeq(c.wire, c.ref); got != c.want {
			t.Errorf("mapWireToSeq(wire=%d, ref=%d) = %d, want %d", c.wire, c.ref, got, c.want)
		}
	}
}

func TestEngineBlockWrapDeny(t *testing.T) {
	fs := newMemFS()
	// 65535 full 8-byte blocks plus a 3-byte final wrapped block (wire 0).
	size := 65535*8 + 3
	fs.addFile("wrap.bin", patternedBytes(size, 'Z'))
	pol := testPolicy()
	pol.Wrap = WrapDeny
	pol.MaxBlkSize = 8
	pol.MaxWindowSize = 1
	e := newTestEngine(t, fs, pol)
	p := testPeer("10.0.0.15", 50015)

	rps := handlePacket(t, e, p, &Packet{
		Opcode:   OpRRQ,
		Filename: "wrap.bin",
		Mode:     ModeOctet,
		Options:  []Option{{Key: "blksize", Value: "8"}},
	})
	if rps[0].Opcode != OpOACK {
		t.Fatalf("expected OACK, got %+v", rps)
	}
	rps = handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 0})
	last := requireDataReply(t, rps)
	if last.Block != 1 || len(last.Data) != 8 {
		t.Fatalf("first wrapped-transfer DATA block=%d len=%d", last.Block, len(last.Data))
	}

	acks := 0
	for {
		rps = handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: last.Block})
		acks++
		if len(rps) == 1 && rps[0].Opcode == OpERROR {
			requireErrorReply(t, rps, ErrCodeIllegalOperation)
			break
		}
		d := requireDataReply(t, rps)
		last = d
		if acks > 65536 {
			t.Fatal("wrap test did not reach the wrap point in time")
		}
	}
	if acks != 65535 {
		t.Errorf("ACK iterations = %d, want 65535 (wrap triggered by ACK of block 65535)", acks)
	}
	if m := e.Metrics(); m.WrapRejections != 1 {
		t.Errorf("WrapRejections = %d want 1", m.WrapRejections)
	}
	if removed := e.Prune(time.Now().Add(time.Hour)); removed != 1 {
		t.Errorf("Prune removed %d terminal sessions, want 1", removed)
	}
	if e.SessionCount() != 0 {
		t.Errorf("session count after prune = %d", e.SessionCount())
	}
}

func TestEngineBlockWrapAllow(t *testing.T) {
	fs := newMemFS()
	size := 65535*8 + 3
	fs.addFile("wrap.bin", patternedBytes(size, 'Z'))
	pol := testPolicy()
	pol.Wrap = WrapAllow
	pol.MaxBlkSize = 8
	pol.MaxWindowSize = 1
	e := newTestEngine(t, fs, pol)
	p := testPeer("10.0.0.16", 50016)

	rps := handlePacket(t, e, p, &Packet{
		Opcode:   OpRRQ,
		Filename: "wrap.bin",
		Mode:     ModeOctet,
		Options:  []Option{{Key: "blksize", Value: "8"}},
	})
	if rps[0].Opcode != OpOACK {
		t.Fatalf("expected OACK, got %+v", rps)
	}
	last := requireDataReply(t, handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 0}))
	if last.Block != 1 || len(last.Data) != 8 {
		t.Fatalf("first DATA block=%d len=%d", last.Block, len(last.Data))
	}

	iterations := 0
	for {
		rps = handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: last.Block})
		iterations++
		d := requireDataReply(t, rps)
		last = d
		if d.Block == 0 {
			if len(d.Data) != 3 {
				t.Fatalf("wrapped final block len=%d, want 3", len(d.Data))
			}
			break
		}
		if iterations > 65536 {
			t.Fatal("wrap-allow test did not reach wire block 0 in time")
		}
	}
	if iterations != 65535 {
		t.Errorf("iterations=%d want 65535", iterations)
	}

	done := handlePacket(t, e, p, &Packet{Opcode: OpACK, Block: 0})
	if len(done) != 0 {
		t.Fatalf("ACK for wrapped final block should complete silently, got %+v", done)
	}
	if m := e.Metrics(); m.TransfersCompleted != 1 || m.WrapRejections != 0 {
		t.Errorf("metrics completed=%d wrapRej=%d", m.TransfersCompleted, m.WrapRejections)
	}
}

func TestEngineTimerRetransmissionAndGiveUp(t *testing.T) {
	fs := newMemFS()
	fs.addFile("timer.bin", patternedBytes(100, 'T'))
	clock := time.Unix(1_700_000_000, 0)
	pol := DefaultPolicy()
	pol.MaxAmplifyRatio = 1_000_000
	pol.MaxRetries = 2
	pol.IdleTimeout = time.Minute
	e, err := NewEngine(Config{Policy: pol, FS: fs, Now: func() time.Time { return clock }})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = e.Close() })
	p := testPeer("10.0.0.17", 50017)

	rps := handlePacket(t, e, p, &Packet{Opcode: OpRRQ, Filename: "timer.bin", Mode: ModeOctet})
	if requireDataReply(t, rps).Block != 1 {
		t.Fatal("expected DATA1")
	}

	clock = clock.Add(31 * time.Second)
	outs := e.Tick()
	if len(outs) != 1 {
		t.Fatalf("Tick outputs = %d, want 1", len(outs))
	}
	if outs[0].Peer.String() != p.String() {
		t.Fatalf("retransmit addressed to %s, want %s", outs[0].Peer, p)
	}
	rep, err := Parse(outs[0].Data)
	if err != nil {
		t.Fatal(err)
	}
	if rep.Opcode != OpDATA || rep.Block != 1 {
		t.Fatalf("retransmit = %s block %d", OpcodeName(rep.Opcode), rep.Block)
	}

	clock = clock.Add(31 * time.Second)
	if outs = e.Tick(); len(outs) != 1 {
		t.Fatalf("second retransmit outputs = %d", len(outs))
	}

	clock = clock.Add(31 * time.Second)
	outs = e.Tick()
	if len(outs) != 1 {
		t.Fatalf("give-up outputs = %d, want 1 ERROR", len(outs))
	}
	rep, err = Parse(outs[0].Data)
	if err != nil {
		t.Fatal(err)
	}
	if rep.Opcode != OpERROR {
		t.Fatalf("expected ERROR after retries exhausted, got %s", OpcodeName(rep.Opcode))
	}
	if m := e.Metrics(); m.Retransmissions != 2 {
		t.Errorf("Retransmissions = %d want 2", m.Retransmissions)
	}
}

func TestEngineMalformedDatagramRepliesError(t *testing.T) {
	e := newTestEngine(t, newMemFS(), testPolicy())
	p := testPeer("10.0.0.20", 50020)

	for _, raw := range [][]byte{nil, {0x00}, {0xff, 0xff, 0x00}, {0x00, byte(OpACK), 0x00, 0x01, 0x02}} {
		rps := handleRaw(t, e, p, raw)
		requireErrorReply(t, rps, ErrCodeIllegalOperation)
	}
	if m := e.Metrics(); m.MalformedPackets != 4 {
		t.Errorf("MalformedPackets = %d want 4", m.MalformedPackets)
	}
}

func TestNewEngineConfigValidation(t *testing.T) {
	if _, err := NewEngine(Config{Policy: DefaultPolicy(), FS: nil}); err == nil {
		t.Error("nil FS must fail")
	}
	bad := DefaultPolicy()
	bad.MaxBlkSize = 1
	if _, err := NewEngine(Config{Policy: bad, FS: newMemFS()}); err == nil {
		t.Error("invalid policy must fail")
	}
	if _, err := NewEngine(Config{FS: newMemFS()}); err != nil {
		t.Errorf("zero Policy should default: %v", err)
	}
}
