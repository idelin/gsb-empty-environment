package amqpsec

import (
	"bytes"
	"testing"
)

func TestParserProtocolHeader(t *testing.T) {
	p := NewParser(Config{FrameMax: 4096})
	frames, err := p.Feed(stream(rawFrame(FrameHeartbeat, 0, nil)))
	if err != nil {
		t.Fatalf("valid protocol header rejected: %v", err)
	}
	if len(frames) != 1 || frames[0].Type != FrameHeartbeat {
		t.Fatalf("expected one heartbeat frame, got %+v", frames)
	}
}

func TestParserRejectsBadProtocolHeader(t *testing.T) {
	cases := map[string][]byte{
		"amqp-0-8":       {'A', 'M', 'Q', 'P', 0, 0, 8, 0},
		"amqp-1-0":       {'A', 'M', 'Q', 'P', 0, 1, 0, 0},
		"wrong-magic":    {'H', 'T', 'T', 'P', 0, 0, 9, 1},
		"truncated-bad":  {'A', 'M', 'Q', 'X'},
		"empty-then-bad": {},
	}
	for name, header := range cases {
		t.Run(name, func(t *testing.T) {
			p := NewParser(Config{})
			data := append(append([]byte{}, header...), rawFrame(FrameHeartbeat, 0, nil)...)
			if name == "empty-then-bad" {
				if _, err := p.Feed(nil); err != nil {
					t.Fatalf("empty feed should not fail: %v", err)
				}
				data = append([]byte{'X'}, rawFrame(FrameHeartbeat, 0, nil)...)
			}
			_, err := p.Feed(data)
			requireViolation(t, err, KindProtocol)
		})
	}
}

func TestParserFragmentedProtocolHeader(t *testing.T) {
	p := NewParser(Config{})
	data := stream(rawFrame(FrameHeartbeat, 0, nil))
	var frames []Frame
	for i := 0; i < len(data); i++ {
		got, err := p.Feed(data[i : i+1])
		if err != nil {
			t.Fatalf("byte %d: %v", i, err)
		}
		frames = append(frames, got...)
	}
	if len(frames) != 1 || frames[0].Type != FrameHeartbeat {
		t.Fatalf("expected one heartbeat frame, got %+v", frames)
	}
}

func TestParserRejectsBadFrameEnd(t *testing.T) {
	for _, end := range []byte{0x00, 0xCF, 0xCE - 1, 0xFF} {
		frame := rawFrame(FrameMethod, 0, methodPayload(10, 10))
		frame[len(frame)-1] = end
		p := NewParser(Config{})
		_, err := p.Feed(stream(frame))
		requireViolation(t, err, KindProtocol)
	}
}

func TestParserRejectsUnknownFrameType(t *testing.T) {
	for _, frameType := range []byte{0, 4, 5, 7, 9, 255} {
		p := NewParser(Config{})
		_, err := p.Feed(stream(rawFrame(frameType, 0, nil)))
		requireViolation(t, err, KindProtocol)
	}
}

func TestParserEnforcesFrameMax(t *testing.T) {
	const frameMax = 16
	payload := make([]byte, frameMax-frameOverhead)

	p := NewParser(Config{FrameMax: frameMax})
	if _, err := p.Feed(stream(rawFrame(FrameBody, 1, payload))); err != nil {
		t.Fatalf("frame exactly at frame-max rejected: %v", err)
	}

	p = NewParser(Config{FrameMax: frameMax})
	_, err := p.Feed(stream(rawFrame(FrameBody, 1, make([]byte, frameMax-frameOverhead+1))))
	requireViolation(t, err, KindFrameMax)
}

func TestParserFrameMaxCheckedBeforePayloadArrives(t *testing.T) {
	p := NewParser(Config{FrameMax: 16})
	header := []byte{FrameBody, 0, 1, 0, 0, 1, 0}
	_, err := p.Feed(stream(header))
	requireViolation(t, err, KindFrameMax)
}

func TestParserRejectsHeartbeatWithPayload(t *testing.T) {
	p := NewParser(Config{})
	_, err := p.Feed(stream(rawFrame(FrameHeartbeat, 0, []byte{1})))
	requireViolation(t, err, KindProtocol)
}

func TestParserLatchesFailure(t *testing.T) {
	p := NewParser(Config{})
	bad := rawFrame(FrameMethod, 0, methodPayload(10, 10))
	bad[len(bad)-1] = 0x00
	_, err1 := p.Feed(stream(bad))
	requireViolation(t, err1, KindProtocol)
	_, err2 := p.Feed(stream(rawFrame(FrameHeartbeat, 0, nil)))
	if err2 != err1 {
		t.Fatalf("expected latched error %v, got %v", err1, err2)
	}
}

func TestParserFrameBoundariesAcrossFeeds(t *testing.T) {
	payload := bytes.Repeat([]byte("x"), 100)
	data := stream(
		rawFrame(FrameMethod, 0, methodPayload(10, 10)),
		rawFrame(FrameBody, 1, payload),
		rawFrame(FrameHeartbeat, 0, nil),
	)
	p := NewParser(Config{})
	var frames []Frame
	for _, cut := range []int{3, 5, 8, 40, 7, 200} {
		if cut > len(data) {
			continue
		}
		got, err := p.Feed(data[:cut])
		if err != nil {
			t.Fatalf("feed of %d bytes failed: %v", cut, err)
		}
		frames = append(frames, got...)
		data = data[cut:]
	}
	got, err := p.Feed(data)
	if err != nil {
		t.Fatalf("final feed failed: %v", err)
	}
	frames = append(frames, got...)
	if len(frames) != 3 {
		t.Fatalf("expected 3 frames, got %d", len(frames))
	}
	if !bytes.Equal(frames[1].Payload, payload) {
		t.Fatal("body payload corrupted across fragmented feeds")
	}
}
