package rtp

import (
	"testing"
	"time"
)

// TestEndToEndBurstLossPipeline drives a realistic receive path:
// RTP sequence state machine -> RTCP RR report block -> compound packet with
// Generic NACK -> wire parse -> simulated retransmissions -> convergence.
func TestEndToEndBurstLossPipeline(t *testing.T) {
	const (
		senderSSRC = uint32(0x0A0B0C0D)
		reporter   = uint32(0x11223344)
		base       = uint16(1000)
		burstStart = uint16(1030)
		burstEnd   = uint16(1046) // 17 consecutive lost packets
		lastSeq    = uint16(1060)
	)

	st := NewSeqState(base)
	st.Update(base)     // probation step 1
	st.Update(base + 1) // probation completes -> validated base = 1001

	gen := NewNackGenerator(NackGeneratorConfig{
		MaxRetries:     3,
		RTT:            25 * time.Millisecond,
		ResendInterval: 25 * time.Millisecond,
	})

	var missingExt []uint32
	for seq := base + 2; seq <= lastSeq; seq++ {
		ext := uint32(seq)
		if seq >= burstStart && seq <= burstEnd {
			missingExt = append(missingExt, ext)
			continue
		}
		// Constant transit (timestamp == arrival in 90kHz units) -> J stays 0.
		if accepted := st.Process(seq, uint32(seq)*3000, uint32(seq)*3000); !accepted {
			t.Fatalf("seq %d not accepted", seq)
		}
	}
	if len(missingExt) != 17 {
		t.Fatalf("burst size = %d, want 17", len(missingExt))
	}
	gen.AddMissing(missingExt...)

	// Receiver report reflects 17 losses over 59 expected packets.
	block := st.ReportBlock(reporter, 0, 0)
	if block.CumulativeLost != 17 {
		t.Fatalf("cumulative lost = %d, want 17", block.CumulativeLost)
	}
	if block.FractionLost != 73 { // floor(256*17/59)
		t.Fatalf("fraction lost = %d, want 73", block.FractionLost)
	}
	if block.HighestSequence != uint32(lastSeq) {
		t.Fatalf("highest = %d, want %d", block.HighestSequence, lastSeq)
	}

	nack := gen.GenerateNACK(0, reporter, senderSSRC)
	if nack == nil || len(nack.Entries) != 1 {
		t.Fatalf("expected single compact NACK entry: %+v", nack)
	}
	if nack.Entries[0] != (NackEntry{PID: burstStart, BLP: 0xFFFF}) {
		t.Fatalf("NACK entry = %+v, want PID %d BLP ffff", nack.Entries[0], burstStart)
	}

	// Build a minimal compound RTCP: RR + Generic NACK, exactly as an SFU
	// receiver would emit, and parse it back off the wire.
	rr := &ReceiverReport{SSRC: reporter, Reports: []ReportBlock{block}}
	compound := &CompoundPacket{Packets: []RTCPPacket{rr, nack}}
	wire, err := compound.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseCompound(wire)
	if err != nil {
		t.Fatalf("parse compound: %v", err)
	}
	if len(parsed.Packets) != 2 {
		t.Fatalf("compound has %d packets", len(parsed.Packets))
	}
	parsedRR := parsed.Packets[0].(*ReceiverReport)
	if parsedRR.Reports[0].CumulativeLost != 17 || parsedRR.Reports[0].FractionLost != 73 {
		t.Fatalf("RR stats mismatch after wire round trip: %+v", parsedRR.Reports[0])
	}
	parsedNACK := parsed.Packets[1].(*GenericNack)
	requested := parsedNACK.NackSequences()
	if len(requested) != 17 {
		t.Fatalf("NACK requests %d sequences, want 17", len(requested))
	}
	for i, seq := range requested {
		if seq != burstStart+uint16(i) {
			t.Fatalf("requested[%d] = %d", i, seq)
		}
	}

	// Throttle: no duplicate before one RTT.
	if gen.GenerateNACK(10, reporter, senderSSRC) != nil {
		t.Fatal("NACK should be throttled within RTT")
	}

	// The SFU forwards retransmissions; every missing packet arrives late and
	// is fed to both the seq tracker and the NACK generator.
	for _, ext := range missingExt {
		seq := uint16(ext)
		if accepted := st.Update(seq); !accepted {
			t.Fatalf("late retransmit seq %d not counted", seq)
		}
		gen.OnPacketReceived(ext)
	}

	if st.CumulativeLost() != 0 {
		t.Fatalf("after repair cumulative lost = %d, want 0", st.CumulativeLost())
	}
	if gen.PendingCount() != 0 {
		t.Fatalf("NACK pending = %d, want 0", gen.PendingCount())
	}
	if gen.GenerateNACK(30, reporter, senderSSRC) != nil {
		t.Fatal("generator must converge (no further NACK)")
	}

	// A second report interval now sees no loss growth.
	block2 := st.ReportBlock(reporter, 0, 0)
	if block2.CumulativeLost != 0 || block2.FractionLost != 0 {
		t.Fatalf("post-repair report block = fraction %d cumulative %d", block2.FractionLost, block2.CumulativeLost)
	}
}

// TestNACKGeneratorWithJitterBufferWatermark verifies the cleanup path where
// the playout buffer advances past un-repaired holes.
func TestNACKGeneratorWithJitterBufferWatermark(t *testing.T) {
	jb := NewJitterBuffer(JitterBufferConfig{
		Capacity: 64, ClockRate: 90000, MinDelay: 0, HoleTimeout: 20 * time.Millisecond,
	})
	gen := NewNackGenerator(NackGeneratorConfig{MaxRetries: 10, RTT: 10 * time.Millisecond})

	// Track losses 500..520; buffer only receives packets after the hole run.
	var losses []uint32
	for seq := uint32(500); seq <= 520; seq++ {
		losses = append(losses, seq)
	}
	gen.AddMissing(losses...)
	for seq := uint32(521); seq <= 530; seq++ {
		pkt := &Packet{PayloadType: 96, SequenceNumber: uint16(seq), Timestamp: seq * 3000, SSRC: 1}
		jb.Push(seq, pkt, 0)
	}

	// Drive the buffer until its watermark passes the loss window.
	for now := int64(0); now <= 2000; now += 25 {
		jb.PopAllReady(now)
		gen.SetPlayoutWatermark(jb.Watermark())
	}
	if gen.PendingCount() != 0 {
		t.Fatalf("watermark cleanup left %d pending", gen.PendingCount())
	}
	if gen.WatermarkCleared != int64(len(losses)) {
		t.Fatalf("WatermarkCleared = %d, want %d", gen.WatermarkCleared, len(losses))
	}
}
