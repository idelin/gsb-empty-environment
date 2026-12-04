package rtp

import (
	"testing"
	"time"
)

func burst17(base uint32) []uint32 {
	out := make([]uint32, 17)
	for i := range out {
		out[i] = base + uint32(i)
	}
	return out
}

func TestBurstLossNACKConvergence(t *testing.T) {
	gen := NewNackGenerator(NackGeneratorConfig{
		MaxRetries:     4,
		RTT:            20 * time.Millisecond,
		ResendInterval: 20 * time.Millisecond,
	})
	burst := burst17(1000)
	gen.AddMissing(burst...)
	if gen.PendingCount() != 17 {
		t.Fatalf("pending = %d, want 17", gen.PendingCount())
	}

	// First request: the 17 consecutive losses collapse into one FCI entry.
	nack := gen.GenerateNACK(0, 0xAA, 0xBB)
	if nack == nil {
		t.Fatal("expected initial NACK")
	}
	if len(nack.Entries) != 1 {
		t.Fatalf("entries = %d, want 1: %+v", len(nack.Entries), nack.Entries)
	}
	e := nack.Entries[0]
	if e.PID != 1000 || e.BLP != 0xFFFF {
		t.Fatalf("burst entry = PID %d BLP %04x, want 1000/ffff", e.PID, e.BLP)
	}
	if len(e.Sequences()) != 17 {
		t.Fatalf("entry covers %d sequences, want 17", len(e.Sequences()))
	}
	if nack.SenderSSRC != 0xAA || nack.MediaSSRC != 0xBB {
		t.Fatalf("ssrc wrong")
	}

	// The emitted RTCP must parse back to the same request.
	wire, err := nack.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseCompound(wire)
	if err != nil {
		t.Fatal(err)
	}
	pn := parsed.Packets[0].(*GenericNack)
	if pn.Entries[0] != e {
		t.Fatalf("wire round trip entry mismatch: %+v vs %+v", pn.Entries[0], e)
	}

	// Within the RTT throttle window no duplicate request is emitted.
	if again := gen.GenerateNACK(10, 0xAA, 0xBB); again != nil {
		t.Fatalf("NACK re-sent too early at 10ms: %+v", again)
	}

	// At one RTT without repair the request is throttled-resend.
	resend := gen.GenerateNACK(20, 0xAA, 0xBB)
	if resend == nil || resend.Entries[0] != e {
		t.Fatalf("expected throttled resend at 20ms: %+v", resend)
	}
	if gen.NackMessages != 2 {
		t.Fatalf("NackMessages = %d, want 2", gen.NackMessages)
	}

	// Retransmissions arrive for every missing packet -> pending drains and
	// the generator converges (no further NACK).
	for _, seq := range burst {
		gen.OnPacketReceived(seq)
	}
	if gen.PendingCount() != 0 {
		t.Fatalf("pending after repair = %d", gen.PendingCount())
	}
	if got := gen.Missing(); len(got) != 0 {
		t.Fatalf("missing list not empty: %v", got)
	}
	if gen.GenerateNACK(40, 0xAA, 0xBB) != nil {
		t.Fatal("NACK still generated after full repair")
	}
	if gen.SequencesCleared != 17 {
		t.Fatalf("SequencesCleared = %d, want 17", gen.SequencesCleared)
	}
}

func TestNACKRetryLimitAndThrottle(t *testing.T) {
	gen := NewNackGenerator(NackGeneratorConfig{
		MaxRetries:     3,
		RTT:            20 * time.Millisecond,
		ResendInterval: 20 * time.Millisecond,
	})
	gen.AddMissing(5000)

	var sends int
	for _, now := range []int64{0, 10, 20, 30, 40, 50, 60} {
		n := gen.GenerateNACK(now, 1, 2)
		if n != nil {
			sends++
			if len(n.Entries) != 1 || n.Entries[0].PID != 5000 {
				t.Fatalf("unexpected NACK at %d: %+v", now, n)
			}
		}
	}
	if sends != 3 {
		t.Fatalf("NACK sends = %d, want exactly 3 (t=0,20,40)", sends)
	}
	if gen.PendingCount() != 0 {
		t.Fatalf("pending after retries exhausted = %d", gen.PendingCount())
	}
	if gen.RetriesExhausted != 1 {
		t.Fatalf("RetriesExhausted = %d, want 1", gen.RetriesExhausted)
	}
	// A later call stays quiet.
	if gen.GenerateNACK(1000, 1, 2) != nil {
		t.Fatal("NACK after exhaustion must be nil")
	}
}

func TestNACKPartialRepairAndRanges(t *testing.T) {
	gen := NewNackGenerator(NackGeneratorConfig{MaxRetries: 5, RTT: time.Millisecond})
	gen.AddMissing(300, 301, 302, 400, 401)

	ranges := gen.MissingRanges()
	if len(ranges) != 2 || ranges[0] != [2]uint32{300, 302} || ranges[1] != [2]uint32{400, 401} {
		t.Fatalf("ranges = %v", ranges)
	}

	// One late retransmission clears a single sequence.
	gen.OnPacketReceived(301)
	if got := gen.Missing(); !equalU32(got, []uint32{300, 302, 400, 401}) {
		t.Fatalf("missing after repair = %v", got)
	}

	nack := gen.GenerateNACK(0, 1, 2)
	if nack == nil || len(nack.Entries) != 2 {
		t.Fatalf("expected two entries (windows 300-302 and 400-401): %+v", nack)
	}
	// Group 300,302 -> PID 300, BLP bit for delta 2 -> 0x0002.
	if nack.Entries[0] != (NackEntry{PID: 300, BLP: 0x0002}) {
		t.Fatalf("entry0 = %+v", nack.Entries[0])
	}
	// Group 400,401 -> PID 400, BLP bit0 -> 0x0001.
	if nack.Entries[1] != (NackEntry{PID: 400, BLP: 0x0001}) {
		t.Fatalf("entry1 = %+v", nack.Entries[1])
	}

	gen.OnPacketReceived(300)
	gen.OnPacketReceived(302)
	gen.OnPacketReceived(400)
	gen.OnPacketReceived(401)
	if gen.PendingCount() != 0 {
		t.Fatal("all sequences should be cleared")
	}
}

func TestNACKWatermarkCleanup(t *testing.T) {
	gen := NewNackGenerator(NackGeneratorConfig{MaxRetries: 5})
	gen.AddMissing(200, 201, 202, 203, 204, 205, 206, 207, 208, 209, 210)

	// Playout advances to 205: sequences < 205 are abandoned.
	gen.SetPlayoutWatermark(205)
	if got := gen.Missing(); !equalU32(got, []uint32{205, 206, 207, 208, 209, 210}) {
		t.Fatalf("missing after watermark = %v", got)
	}
	if gen.WatermarkCleared != 5 {
		t.Fatalf("WatermarkCleared = %d, want 5", gen.WatermarkCleared)
	}

	// New losses below the watermark are ignored.
	gen.AddMissing(199, 204)
	if gen.PendingCount() != 6 {
		t.Fatalf("pending = %d, want 6", gen.PendingCount())
	}

	// Advancing further clears the rest.
	gen.SetPlayoutWatermark(211)
	if gen.PendingCount() != 0 {
		t.Fatalf("pending = %d after full advance", gen.PendingCount())
	}
}

func TestNACKWrapBurst(t *testing.T) {
	gen := NewNackGenerator(NackGeneratorConfig{MaxRetries: 2})
	gen.AddMissing(65534, 65535, 65536, 65537) // u16: 65534,65535,0,1
	nack := gen.GenerateNACK(0, 1, 2)
	if nack == nil || len(nack.Entries) != 1 {
		t.Fatalf("wrap burst should be one entry: %+v", nack)
	}
	e := nack.Entries[0]
	if e.PID != 65534 || e.BLP != 0x0007 {
		t.Fatalf("wrap entry = %+v", e)
	}
	if seqs := e.Sequences(); !equalU16(seqs, []uint16{65534, 65535, 0, 1}) {
		t.Fatalf("wrap sequences = %v", seqs)
	}
}

func TestNACKBoundedPendingEviction(t *testing.T) {
	gen := NewNackGenerator(NackGeneratorConfig{MaxPending: 4, MaxRetries: 5})
	gen.AddMissing(1, 2, 3, 4, 5)
	if gen.PendingCount() != 4 {
		t.Fatalf("pending = %d, want 4", gen.PendingCount())
	}
	if got := gen.Missing(); !equalU32(got, []uint32{2, 3, 4, 5}) {
		t.Fatalf("eviction should drop oldest 1: %v", got)
	}
	if gen.Evicted != 1 {
		t.Fatalf("Evicted = %d, want 1", gen.Evicted)
	}
}

func TestNACKGenerateRTCPBytes(t *testing.T) {
	gen := NewNackGenerator(NackGeneratorConfig{MaxRetries: 2})
	gen.AddMissing(42)
	wire, err := gen.GenerateNACKRTCP(0, 7, 8)
	if err != nil {
		t.Fatal(err)
	}
	if len(wire) == 0 {
		t.Fatal("expected RTCP bytes")
	}
	parsed, err := ParseCompound(wire)
	if err != nil {
		t.Fatal(err)
	}
	nack := parsed.Packets[0].(*GenericNack)
	if nack.SenderSSRC != 7 || nack.MediaSSRC != 8 || nack.Entries[0].PID != 42 {
		t.Fatalf("RTCP NACK wrong: %+v", nack)
	}
	// Throttled with default 20ms interval at t=1 -> nil bytes.
	wire2, err := gen.GenerateNACKRTCP(1, 7, 8)
	if err != nil || wire2 != nil {
		t.Fatalf("throttled call returned %v err=%v", wire2, err)
	}
}

func equalU32(a, b []uint32) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func equalU16(a, b []uint16) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
