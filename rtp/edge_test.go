package rtp

import (
	"sync"
	"testing"
	"time"
)

func TestPacketHeaderLength(t *testing.T) {
	p := buildSampleRTP(t)
	wire, err := p.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	got, err := UnmarshalPacket(wire)
	if err != nil {
		t.Fatal(err)
	}
	// 12 fixed + 8 CSRC + 4 ext header + 20 ext data = 44.
	if got.HeaderLength() != 44 {
		t.Fatalf("HeaderLength = %d, want 44", got.HeaderLength())
	}
	if got.HeaderLength()+len(got.Payload)+got.PaddingSize != len(wire) {
		t.Fatalf("header(%d)+payload(%d)+pad(%d) != wire %d",
			got.HeaderLength(), len(got.Payload), got.PaddingSize, len(wire))
	}

	plain := &Packet{PayloadType: 96, SequenceNumber: 1, Timestamp: 1, SSRC: 1, Payload: []byte("abc")}
	if plain.HeaderLength() != 12 {
		t.Fatalf("plain HeaderLength = %d, want 12", plain.HeaderLength())
	}
}

func TestGenericRTPFeedbackOtherFMT(t *testing.T) {
	fb := &RTPFeedback{FMT: 7, SenderSSRC: 1, MediaSSRC: 2, FCI: []byte{0xDE, 0xAD, 0xBE, 0xEF}}
	wire, err := fb.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	pkt, err := ParseRTCP(wire)
	if err != nil {
		t.Fatal(err)
	}
	parsed, ok := pkt.(*RTPFeedback)
	if !ok {
		t.Fatalf("got %T, want *RTPFeedback", pkt)
	}
	if parsed.FMT != 7 || parsed.SenderSSRC != 1 || parsed.MediaSSRC != 2 ||
		len(parsed.FCI) != 4 || parsed.FCI[0] != 0xDE {
		t.Fatalf("generic feedback wrong: %+v", parsed)
	}
}

func TestPayloadFeedbackPLI(t *testing.T) {
	// PSFB FMT=1 (PLI) has no FCI.
	pli := &PayloadFeedback{FMT: 1, SenderSSRC: 10, MediaSSRC: 20}
	wire, err := pli.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if wire[1] != RTCPTypePSFB || wire[0]&0x1f != 1 {
		t.Fatalf("PLI header wrong: %02x %02x", wire[0], wire[1])
	}
	pkt, err := ParseCompound(wire)
	if err != nil {
		t.Fatal(err)
	}
	parsed, ok := pkt.Packets[0].(*PayloadFeedback)
	if !ok {
		t.Fatalf("got %T", pkt.Packets[0])
	}
	if parsed.FMT != 1 || parsed.MediaSSRC != 20 {
		t.Fatalf("PLI wrong: %+v", parsed)
	}
}

func TestNackGeneratorConcurrent(t *testing.T) {
	gen := NewNackGenerator(NackGeneratorConfig{MaxRetries: 3, RTT: time.Millisecond})
	var wg sync.WaitGroup
	for w := 0; w < 4; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			for i := 0; i < 500; i++ {
				seq := uint32(w*1000 + i)
				gen.AddMissing(seq)
				if i%3 == 0 {
					gen.OnPacketReceived(seq)
				}
				_ = gen.GenerateNACK(int64(i), 1, 2)
				if i%50 == 0 {
					gen.SetPlayoutWatermark(uint32(w*1000 + i - 10))
				}
				_ = gen.Missing()
			}
		}(w)
	}
	wg.Wait()
}

func TestJitterBufferConcurrent(t *testing.T) {
	jb := NewJitterBuffer(JitterBufferConfig{Capacity: 64, MinDelay: 0, HoleTimeout: time.Millisecond})
	var wg sync.WaitGroup
	for w := 0; w < 4; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			for i := 0; i < 200; i++ {
				seq := uint32(w*1000 + i)
				pkt := &Packet{PayloadType: 96, SequenceNumber: uint16(seq), Timestamp: uint32(i * 3000), SSRC: 1}
				jb.Push(seq, pkt, int64(i))
				_ = jb.PopReady(int64(i + 100))
				_ = jb.Watermark()
			}
		}(w)
	}
	wg.Wait()
}
