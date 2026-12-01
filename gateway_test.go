package wgverify_test

import (
	"errors"
	"sync"
	"testing"
	"time"

	"formal.local/w02-a0d9cfa0d3"
)

func newDeterministicGateway(t *testing.T, load bool) (*wgverify.Gateway, *fakeClock, [32]byte) {
	t.Helper()
	var secret [32]byte
	for i := range secret {
		secret[i] = byte(0x55 + i)
	}
	clock := newFakeClock(testTime())
	authority := wgverify.NewCookieAuthority(
		wgverify.WithClock(clock.Now),
		wgverify.WithRotation(2*time.Minute),
		wgverify.WithInitialSalt(secret, clock.Now()),
	)
	gw := wgverify.NewGatewayWithAuthority(authority)
	gw.SetUnderLoad(load)
	return gw, clock, secret
}

func challengeCookie(t *testing.T, result wgverify.HandshakeResult) [32]byte {
	t.Helper()
	if result.Action != wgverify.ActionCookieChallenge {
		t.Fatalf("expected cookie challenge, got action=%s err=%v", result.Action, result.Err)
	}
	pkt, err := wgverify.ParseFrame(result.CookieReply)
	if err != nil {
		t.Fatalf("challenge frame invalid: %v", err)
	}
	if pkt.Type != wgverify.FrameTypeCookieReply {
		t.Fatalf("challenge type = %d", pkt.Type)
	}
	return pkt.CookieReply.CookieToken()
}

func TestGatewayInitiationAcceptsValidFrame(t *testing.T) {
	gw, clock, _ := newDeterministicGateway(t, false)
	pub := testStaticPub()
	src := testSource()
	now := clock.Now()
	ts := wgverify.TAI64NFromTime(now)

	frame := sealedInitiation(t, pub, ts, nil) // MAC2 absent; load off
	result := gw.CheckHandshake(frame, "peer-a", pub[:], src, now)
	if result.Action != wgverify.ActionAccept {
		t.Fatalf("action=%s err=%v", result.Action, result.Err)
	}
	if result.TAI != ts {
		t.Fatalf("decoded TAI = %+v want %+v", result.TAI, ts)
	}
}

func TestGatewayInvalidMAC1IsSilentlyDropped(t *testing.T) {
	gw, clock, _ := newDeterministicGateway(t, true) // even under load, MAC1 comes first
	pub := testStaticPub()
	src := testSource()
	now := clock.Now()
	ts := wgverify.TAI64NFromTime(now)

	t.Run("zero mac1", func(t *testing.T) {
		frame := sealedInitiation(t, pub, ts, nil)
		for i := wgverify.InitiationMAC1Offset; i < wgverify.InitiationMAC1Offset+16; i++ {
			frame[i] = 0
		}
		result := gw.CheckHandshake(frame, "peer-a", pub[:], src, now)
		if result.Action != wgverify.ActionDrop {
			t.Fatalf("action=%s want drop (silent)", result.Action)
		}
		if result.CookieReply != nil {
			t.Fatal("invalid MAC1 must not produce a cookie challenge")
		}
	})

	t.Run("tampered after sealing", func(t *testing.T) {
		frame := sealedInitiation(t, pub, ts, nil)
		frame[wgverify.InitiationEphemeralOffset] ^= 0x01
		result := gw.CheckHandshake(frame, "peer-a", pub[:], src, now)
		if result.Action != wgverify.ActionDrop || result.CookieReply != nil {
			t.Fatalf("action=%s challenge=%v err=%v", result.Action, result.CookieReply != nil, result.Err)
		}
	})

	t.Run("malformed bytes", func(t *testing.T) {
		result := gw.CheckHandshake([]byte{1, 2, 3, 4, 5}, "peer-a", pub[:], src, now)
		if result.Action != wgverify.ActionDrop {
			t.Fatalf("action=%s", result.Action)
		}
	})

	t.Run("wrong static key", func(t *testing.T) {
		frame := sealedInitiation(t, pub, ts, nil)
		var other [32]byte
		for i := range other {
			other[i] = byte(0xEE + i)
		}
		result := gw.CheckHandshake(frame, "peer-a", other[:], src, now)
		if result.Action != wgverify.ActionDrop {
			t.Fatalf("action=%s err=%v", result.Action, result.Err)
		}
	})
}

func TestGatewayUnderLoadCookieChallengeAndMAC2Recovery(t *testing.T) {
	gw, clock, _ := newDeterministicGateway(t, true)
	pub := testStaticPub()
	src := testSource()
	now := clock.Now()
	ts0 := wgverify.TAI64NFromTime(now)

	// First contact: valid MAC1 but no MAC2 under load -> Type 3 challenge.
	frame := sealedInitiation(t, pub, ts0, nil)
	result := gw.CheckHandshake(frame, "peer-a", pub[:], src, now)
	cookie := challengeCookie(t, result)

	pkt, err := wgverify.ParseFrame(result.CookieReply)
	if err != nil {
		t.Fatal(err)
	}
	if pkt.CookieReply.ReceiverIndex() != 0x11223344 {
		t.Fatalf("challenge receiver index = %#x, want initiation sender 0x11223344", pkt.CookieReply.ReceiverIndex())
	}

	// The client proves possession of the source-bound cookie via MAC2.
	sealInitiationMAC2(frame, cookie[:])
	result = gw.CheckHandshake(frame, "peer-a", pub[:], src, now)
	if result.Action != wgverify.ActionAccept {
		t.Fatalf("valid MAC2 recovery rejected: action=%s err=%v", result.Action, result.Err)
	}

	// Replaying the identical handshake (same TAI64N) is blocked by the
	// monotonic timestamp state machine.
	replay := gw.CheckHandshake(frame, "peer-a", pub[:], src, now)
	if replay.Action != wgverify.ActionReject || !errors.Is(replay.Err, wgverify.ErrTimestampReplay) {
		t.Fatalf("replay result action=%s err=%v want ActionReject/ErrTimestampReplay", replay.Action, replay.Err)
	}

	// A fresh handshake with a newer TAI64N and the same cookie is accepted.
	ts1 := wgverify.TAI64NFromTime(now.Add(time.Second))
	frame2 := sealedInitiation(t, pub, ts1, cookie[:])
	result = gw.CheckHandshake(frame2, "peer-a", pub[:], src, now)
	if result.Action != wgverify.ActionAccept {
		t.Fatalf("newer timestamp rejected: action=%s err=%v", result.Action, result.Err)
	}

	// A MAC2 built with an unrelated cookie is still challenged.
	bogus := make([]byte, wgverify.CookieTokenSize)
	for i := range bogus {
		bogus[i] = byte(i)
	}
	badMAC2 := sealedInitiation(t, pub, ts1, bogus)
	badResult := gw.CheckHandshake(badMAC2, "peer-a", pub[:], src, now)
	if badResult.Action != wgverify.ActionCookieChallenge {
		t.Fatalf("bogus MAC2 action=%s err=%v", badResult.Action, badResult.Err)
	}
}

func TestGatewayUnderLoadResponseCookieChallenge(t *testing.T) {
	gw, clock, _ := newDeterministicGateway(t, true)
	pub := testStaticPub()
	src := testSource()
	now := clock.Now()

	frame := sealedResponse(t, pub, nil)
	result := gw.CheckHandshake(frame, "peer-b", pub[:], src, now)
	cookie := challengeCookie(t, result)

	pkt, _ := wgverify.ParseFrame(result.CookieReply)
	if pkt.CookieReply.ReceiverIndex() != 0x11223344 {
		t.Fatalf("response challenge must echo receiver index 0x11223344, got %#x",
			pkt.CookieReply.ReceiverIndex())
	}

	sealResponseMAC2(frame, cookie[:])
	result = gw.CheckHandshake(frame, "peer-b", pub[:], src, now)
	if result.Action != wgverify.ActionAccept {
		t.Fatalf("response MAC2 recovery: action=%s err=%v", result.Action, result.Err)
	}
}

func TestGatewayPeerTimestampIsolation(t *testing.T) {
	gw, clock, _ := newDeterministicGateway(t, false)
	pub := testStaticPub()
	src := testSource()
	now := clock.Now()
	ts := wgverify.TAI64NFromTime(now)

	frameA := sealedInitiation(t, pub, ts, nil)
	if r := gw.CheckHandshake(frameA, "peer-a", pub[:], src, now); r.Action != wgverify.ActionAccept {
		t.Fatalf("peer-a first: %s %v", r.Action, r.Err)
	}
	frameB := sealedInitiation(t, pub, ts, nil)
	if r := gw.CheckHandshake(frameB, "peer-b", pub[:], src, now); r.Action != wgverify.ActionAccept {
		t.Fatalf("peer-b same timestamp should be independent: %s %v", r.Action, r.Err)
	}
	frameAReplay := sealedInitiation(t, pub, ts, nil)
	r := gw.CheckHandshake(frameAReplay, "peer-a", pub[:], src, now)
	if r.Action != wgverify.ActionReject || !errors.Is(r.Err, wgverify.ErrTimestampReplay) {
		t.Fatalf("peer-a replay: %s %v", r.Action, r.Err)
	}
}

func TestGatewayTransportDataPlane(t *testing.T) {
	gw, clock, _ := newDeterministicGateway(t, false)
	now := clock.Now()
	session := wgverify.NewTransportSession(now)

	first := transportFrame(0xAA000001, 0, alignedPayload(16))
	if _, err := gw.CheckTransport(first, session, now.Add(time.Second)); err != nil {
		t.Fatalf("counter 0: %v", err)
	}

	// Out-of-order arrival accepted.
	for _, c := range []uint64{5, 4, 6} {
		frame := transportFrame(0xAA000001, c, alignedPayload(16))
		if _, err := gw.CheckTransport(frame, session, now.Add(2*time.Second)); err != nil {
			t.Fatalf("out-of-order counter %d: %v", c, err)
		}
	}

	// Duplicate of the first frame rejected.
	if _, err := gw.CheckTransport(first, session, now.Add(3*time.Second)); !errors.Is(err, wgverify.ErrCounterReplay) {
		t.Fatalf("duplicate transport frame err=%v want ErrCounterReplay", err)
	}

	// Expired session hard block.
	expired := wgverify.NewTransportSession(now)
	frame := transportFrame(0xAA000001, 0, alignedPayload(16))
	if _, err := gw.CheckTransport(frame, expired, now.Add(180*time.Second)); !errors.Is(err, wgverify.ErrSessionExpired) {
		t.Fatalf("expired session err=%v want ErrSessionExpired", err)
	}

	// Counter cutoff hard block.
	limited := wgverify.NewTransportSession(now)
	limitFrame := transportFrame(0xAA000001, wgverify.RejectAfterMessages, alignedPayload(16))
	if _, err := gw.CheckTransport(limitFrame, limited, now.Add(time.Second)); !errors.Is(err, wgverify.ErrCounterLimit) {
		t.Fatalf("counter limit err=%v want ErrCounterLimit", err)
	}

	// Nil session is a usage error, not a panic.
	if _, err := gw.CheckTransport(first, nil, now); err == nil {
		t.Fatal("nil session must return an error")
	}
}

func TestGatewayConcurrentState(t *testing.T) {
	gw, _, _ := newDeterministicGateway(t, false)
	tracker := gw.Timestamps()
	window := wgverify.NewCounterWindow()

	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			peer := "concurrent-peer"
			for i := uint64(0); i < 200; i++ {
				ts := wgverify.TAI64N{Seconds: uint64(g*100000 + int(i)), Nanoseconds: uint32(i)}
				_ = tracker.Check(peer+string(rune('a'+g%26)), ts)
				_ = window.Check(uint64(g*1000000) + i)
			}
		}(g)
	}
	wg.Wait()
}
