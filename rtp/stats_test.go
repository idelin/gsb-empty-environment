package rtp

import "testing"

func TestEncodeDecodeSigned24(t *testing.T) {
	cases := []struct {
		v        int32
		wire     [3]byte
		saturate bool
	}{
		{0, [3]byte{0x00, 0x00, 0x00}, false},
		{1, [3]byte{0x00, 0x00, 0x01}, false},
		{17, [3]byte{0x00, 0x00, 0x11}, false},
		{1_000_000, [3]byte{0x0F, 0x42, 0x40}, false},
		{-1, [3]byte{0xFF, 0xFF, 0xFF}, false},
		{-2, [3]byte{0xFF, 0xFF, 0xFE}, false},
		{-17, [3]byte{0xFF, 0xFF, 0xEF}, false},
		{-1_000_000, [3]byte{0xF0, 0xBD, 0xC0}, false},
		{Signed24Max, [3]byte{0x7F, 0xFF, 0xFF}, false},
		{Signed24Min, [3]byte{0x80, 0x00, 0x00}, false},
		{Signed24Max + 1, [3]byte{0x7F, 0xFF, 0xFF}, true},
		{Signed24Min - 1, [3]byte{0x80, 0x00, 0x00}, true},
		{9_000_000, [3]byte{0x7F, 0xFF, 0xFF}, true},
		{-9_000_000, [3]byte{0x80, 0x00, 0x00}, true},
	}
	for _, tc := range cases {
		got := EncodeSigned24(tc.v)
		if got != tc.wire {
			t.Errorf("EncodeSigned24(%d) = %02x %02x %02x, want %02x %02x %02x",
				tc.v, got[0], got[1], got[2], tc.wire[0], tc.wire[1], tc.wire[2])
		}
		if !tc.saturate {
			if back := DecodeSigned24(got[:]); back != tc.v {
				t.Errorf("DecodeSigned24(Encode(%d)) = %d", tc.v, back)
			}
		} else if back := DecodeSigned24(got[:]); tc.v > 0 && back != Signed24Max {
			t.Errorf("positive saturation for %d decoded to %d, want %d", tc.v, back, Signed24Max)
		} else if tc.v < 0 && back != Signed24Min {
			t.Errorf("negative saturation for %d decoded to %d, want %d", tc.v, back, Signed24Min)
		}
	}
}

func TestJitterA8HandComputed(t *testing.T) {
	j := &JitterEstimator{}
	// (rtpTimestamp, arrival) pairs chosen so transit T = arrival-ts and
	// the modular D series is 0, 20, 20, 20, 20 after initialization.
	steps := []struct {
		ts, arrival uint32
		wantJitter  uint32
	}{
		{0, 0, 0},       // first sample initializes, no update
		{1000, 1000, 0}, // T=0, D=0 -> J stays 0
		{2000, 2020, 1}, // T=20, D=20 -> J = (20-0)/16 = 1
		{3000, 3040, 2}, // T=40, D=20 -> J = 1 + 19/16 = 2
		{4000, 4060, 3}, // T=60, D=20 -> J = 2 + 18/16 = 3
		{5000, 5080, 4}, // T=80, D=20 -> J = 3 + 17/16 = 4
		{6000, 6080, 4}, // T=80 again -> D=0 -> J = 4 + (-4)/16 = 4 (truncation toward zero)
	}
	for i, st := range steps {
		j.Observe(st.ts, st.arrival)
		if j.Jitter != st.wantJitter {
			t.Errorf("step %d: J = %d, want %d (transit=%d)", i, j.Jitter, st.wantJitter, j.Transit)
		}
	}
}

func TestJitterA8SpikeAndDecay(t *testing.T) {
	j := &JitterEstimator{}
	j.Observe(0, 0)
	j.Observe(100, 100) // T=0
	j.Observe(200, 220) // T=20 D=20 J=1
	j.Observe(300, 340) // T=40 D=20 J=2
	j.Observe(400, 460) // T=60 D=20 J=3
	j.Observe(500, 580) // T=80 D=20 J=4
	j.Observe(600, 840) // T=240 D=160 -> J = 4 + 156/16 = 13
	if j.Jitter != 13 {
		t.Fatalf("after spike J = %d, want 13", j.Jitter)
	}
	// Zero-D samples shrink J slowly via truncated signed division.
	j.Observe(700, 700+240) // T=240 D=0 -> J = 13 + (-13)/16 = 13
	if j.Jitter != 13 {
		t.Fatalf("after zero D J = %d, want 13", j.Jitter)
	}
	j.Observe(800, 800+240) // T=240 D=0 -> still 13
	if j.Jitter != 13 {
		t.Fatalf("second zero D J = %d, want 13", j.Jitter)
	}
}

func TestJitterModularTransitWrap(t *testing.T) {
	j := &JitterEstimator{}
	j.Observe(1000, 1000) // transit 0
	// arrival - timestamp wraps modulo 2^32 to 8192.
	j.Observe(0xFFFFF000, 0x00001000)
	if j.Transit != 8192 {
		t.Fatalf("transit = %d, want 8192", j.Transit)
	}
	if j.Jitter != 512 { // |D|=8192 -> 8192/16
		t.Fatalf("J = %d, want 512", j.Jitter)
	}
}

func TestClockUnitConversion(t *testing.T) {
	if got := MillisToClockUnits(1000, 90000); got != 90000 {
		t.Fatalf("MillisToClockUnits = %d", got)
	}
	if got := ClockUnitsToMillis(90000, 90000); got != 1000 {
		t.Fatalf("ClockUnitsToMillis = %d", got)
	}
	if got := MillisToClockUnits(20, 48000); got != 960 {
		t.Fatalf("20ms@48k = %d, want 960", got)
	}
}
