package rtp

import (
	"testing"
	"time"
)

func testPacket(seq uint16, ts uint32) *Packet {
	return &Packet{PayloadType: 96, SequenceNumber: seq, Timestamp: ts, SSRC: 1, Payload: []byte("p")}
}

func TestJitterBufferReordersContiguous(t *testing.T) {
	jb := NewJitterBuffer(JitterBufferConfig{
		Capacity:     16,
		ClockRate:    1000, // timestamp units = milliseconds
		MinDelay:     0,
		MaxDelay:     time.Second,
		JitterFactor: 1,
	})
	// First observed seq establishes the watermark; later packets arrive out
	// of order and must be delivered in sequence.
	jb.Push(10, testPacket(10, 0), 0)
	jb.Push(12, testPacket(12, 24), 24)
	jb.Push(11, testPacket(11, 12), 12)

	got := jb.PopAllReady(1000)
	if len(got) != 3 {
		t.Fatalf("pop count = %d, want 3", len(got))
	}
	wantSeq := []uint16{10, 11, 12}
	for i, pkt := range got {
		if pkt.SequenceNumber != wantSeq[i] {
			t.Fatalf("delivery[%d] seq = %d, want %d", i, pkt.SequenceNumber, wantSeq[i])
		}
	}
	if jb.Watermark() != 13 {
		t.Fatalf("watermark = %d, want 13", jb.Watermark())
	}
}

func TestJitterBufferPlayoutDelay(t *testing.T) {
	jb := NewJitterBuffer(JitterBufferConfig{
		Capacity: 8, ClockRate: 1000,
		MinDelay: 50 * time.Millisecond, MaxDelay: 500 * time.Millisecond,
	})
	jb.Push(1, testPacket(1, 0), 0) // constant transit -> jitter 0 -> target = min 50ms
	if d := jb.TargetDelay(); d != 50*time.Millisecond {
		t.Fatalf("target delay = %v, want 50ms", d)
	}
	if pkt := jb.PopReady(49); pkt != nil {
		t.Fatal("packet played before adaptive deadline")
	}
	if pkt := jb.PopReady(50); pkt == nil || pkt.SequenceNumber != 1 {
		t.Fatalf("packet not ready at deadline: %v", pkt)
	}
}

func TestJitterBufferAdaptiveDelayTracksJitter(t *testing.T) {
	jb := NewJitterBuffer(JitterBufferConfig{
		Capacity: 16, ClockRate: 1000,
		MinDelay: 10 * time.Millisecond, MaxDelay: 200 * time.Millisecond,
		JitterFactor: 4,
	})
	// Same D series as TestJitterA8SpikeAndDecay, expressed in ms units.
	series := []struct {
		seq           uint32
		ts, arrivalMs int64
	}{
		{1, 0, 0},
		{2, 100, 100},
		{3, 200, 220},
		{4, 300, 340},
		{5, 400, 460},
		{6, 500, 580},
		{7, 600, 840}, // D spike 160 -> J=13
	}
	for _, s := range series {
		jb.Push(s.seq, testPacket(uint16(s.seq), uint32(s.ts)), s.arrivalMs)
	}
	if j := jb.Jitter(); j != 13 {
		t.Fatalf("buffer jitter = %d, want 13", j)
	}
	// target = 10ms + 4 * 13ms = 62ms.
	if d := jb.TargetDelay(); d != 62*time.Millisecond {
		t.Fatalf("adaptive target = %v, want 62ms", d)
	}
}

func TestJitterBufferHoleTimeoutAdvancesWatermark(t *testing.T) {
	jb := NewJitterBuffer(JitterBufferConfig{
		Capacity: 16, ClockRate: 1000,
		MinDelay: 0, MaxDelay: time.Second, HoleTimeout: 50 * time.Millisecond,
	})
	jb.Push(10, testPacket(10, 0), 0)
	jb.Push(12, testPacket(12, 24), 24) // 11 missing

	if pkt := jb.PopReady(0); pkt == nil || pkt.SequenceNumber != 10 {
		t.Fatal("head 10 should play immediately")
	}
	if pkt := jb.PopReady(0); pkt != nil {
		t.Fatal("hole 11 must block until timeout")
	}
	if pkt := jb.PopReady(49); pkt != nil {
		t.Fatal("hole should not be skipped before 50ms")
	}
	if pkt := jb.PopReady(50); pkt == nil || pkt.SequenceNumber != 12 {
		t.Fatalf("after hole timeout packet 12 should play: %v", pkt)
	}
	if jb.Watermark() != 13 {
		t.Fatalf("watermark = %d, want 13", jb.Watermark())
	}
}

func TestJitterBufferCapacityEviction(t *testing.T) {
	jb := NewJitterBuffer(JitterBufferConfig{
		Capacity: 3, ClockRate: 1000, MinDelay: 0, MaxDelay: time.Second,
		HoleTimeout: 10 * time.Millisecond,
	})
	for _, seq := range []uint32{1, 2, 3} {
		jb.Push(seq, testPacket(uint16(seq), uint32(seq*10)), int64(seq*10))
	}
	// Fourth push evicts oldest (seq 1, the current head).
	if !jb.Push(4, testPacket(4, 40), 40) {
		t.Fatal("push 4 rejected")
	}
	if evicted := jb.DrainEvicted(); !equalU32(evicted, []uint32{1}) {
		t.Fatalf("evicted = %v, want [1]", evicted)
	}
	if jb.Buffered() != 3 {
		t.Fatalf("buffered = %d, want 3", jb.Buffered())
	}
	// The evicted head becomes a hole; after the timeout the remaining
	// packets drain in order 2,3,4.
	var delivered []uint16
	for now := int64(0); now <= 100; now += 10 {
		for {
			pkt := jb.PopReady(now)
			if pkt == nil {
				break
			}
			delivered = append(delivered, pkt.SequenceNumber)
		}
	}
	if !equalU16(delivered, []uint16{2, 3, 4}) {
		t.Fatalf("delivered = %v, want [2 3 4]", delivered)
	}
}

func TestJitterBufferDuplicateIgnored(t *testing.T) {
	jb := NewJitterBuffer(JitterBufferConfig{Capacity: 8, MinDelay: 0})
	if !jb.Push(1, testPacket(1, 0), 0) {
		t.Fatal("first push should succeed")
	}
	if jb.Push(1, testPacket(1, 0), 1) {
		t.Fatal("duplicate sequence must be ignored")
	}
	if jb.Buffered() != 1 {
		t.Fatalf("buffered = %d, want 1", jb.Buffered())
	}
}

func TestJitterBufferWatermarkSyncsNackGenerator(t *testing.T) {
	jb := NewJitterBuffer(JitterBufferConfig{
		Capacity: 32, ClockRate: 1000, MinDelay: 0, HoleTimeout: 10 * time.Millisecond,
	})
	gen := NewNackGenerator(NackGeneratorConfig{MaxRetries: 5})
	// Losses 100..110 are tracked by the NACK generator; the buffer only
	// holds the post-hole packets.
	gen.AddMissing(100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110)
	jb.Push(111, testPacket(111, 0), 0)

	// Advance the buffer through its hole timeout; watermark passes 111.
	for now := int64(0); now <= 100; now += 10 {
		jb.PopReady(now)
	}
	wm := jb.Watermark()
	if wm <= 111 {
		t.Fatalf("watermark = %d, expected advance past 111", wm)
	}
	gen.SetPlayoutWatermark(wm)
	if gen.PendingCount() != 0 {
		t.Fatalf("NACK pending after watermark sync = %d", gen.PendingCount())
	}
}
