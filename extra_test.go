package wgverify_test

import (
	"errors"
	"net"
	"testing"
	"time"

	"formal.local/w02-a0d9cfa0d3"
)

func TestGatewayDefaultAndConstructors(t *testing.T) {
	// The default constructor wires a random-salt authority and real clock;
	// a load-off handshake still verifies MAC1 + TAI.
	gw := wgverify.NewGateway()
	if gw.UnderLoad() {
		t.Fatal("new gateway must start with Under Load=false")
	}
	gw.SetUnderLoad(true)
	if !gw.UnderLoad() {
		t.Fatal("SetUnderLoad(true) did not take effect")
	}
	gw.SetUnderLoad(false)

	pub := testStaticPub()
	now := time.Unix(1700000000, 0).UTC()
	ts := wgverify.TAI64NFromTime(now)
	frame := sealedInitiation(t, pub, ts, nil)
	result := gw.CheckHandshake(frame, "default-peer", pub[:], testSource(), now)
	if result.Action != wgverify.ActionAccept {
		t.Fatalf("default gateway accept: %s %v", result.Action, result.Err)
	}

	// A nil authority falls back to a usable default.
	gwNil := wgverify.NewGatewayWithAuthority(nil)
	if gwNil.CookieAuthority() == nil {
		t.Fatal("nil authority must be replaced")
	}

	// Type 3/4 frames are not handshake inputs.
	cookieFrame := cookieReplyFrame(1, [24]byte{}, [32]byte{})
	r := gw.CheckHandshake(cookieFrame, "p", pub[:], testSource(), now)
	if r.Action != wgverify.ActionDrop || !errors.Is(r.Err, wgverify.ErrUnknownFrameType) {
		t.Fatalf("cookie frame into handshake: action=%s err=%v", r.Action, r.Err)
	}
	transportFrame := transportFrame(1, 0, alignedPayload(16))
	r = gw.CheckHandshake(transportFrame, "p", pub[:], testSource(), now)
	if r.Action != wgverify.ActionDrop || !errors.Is(r.Err, wgverify.ErrUnknownFrameType) {
		t.Fatalf("transport frame into handshake: action=%s err=%v", r.Action, r.Err)
	}

	// VerifyPacket is the raw parsing entry point.
	if _, err := wgverify.VerifyPacket(frame); err != nil {
		t.Fatalf("VerifyPacket: %v", err)
	}
}

func TestConstantTimeEqualHelper(t *testing.T) {
	a := []byte("0123456789abcdef")
	b := []byte("0123456789abcdef")
	c := []byte("0123456789abcdeF")
	if !wgverify.ConstantTimeEqual(a, b) {
		t.Fatal("equal slices must compare equal")
	}
	if wgverify.ConstantTimeEqual(a, c) {
		t.Fatal("different slices must compare unequal")
	}
	if wgverify.ConstantTimeEqual(a, a[:10]) {
		t.Fatal("different lengths must compare unequal")
	}
}

func TestCookiePureIPv6Source(t *testing.T) {
	var salt [32]byte
	for i := range salt {
		salt[i] = byte(i)
	}
	v6 := wgverify.SourceEndpoint{IP: net.ParseIP("2001:db8::1"), Port: 443}
	cookie := wgverify.DeriveCookie(salt[:], v6)
	if cookie == [32]byte{} {
		t.Fatal("IPv6 cookie must be non-empty")
	}
	again := wgverify.DeriveCookie(salt[:], v6)
	if cookie != again {
		t.Fatal("IPv6 cookie not deterministic")
	}
	if got := v6.String(); got != "[2001:db8::1]:443" {
		t.Fatalf("endpoint string = %q", got)
	}
}

func TestActionString(t *testing.T) {
	cases := map[wgverify.Action]string{
		wgverify.ActionAccept:          "accept",
		wgverify.ActionDrop:            "drop",
		wgverify.ActionCookieChallenge: "cookie_challenge",
		wgverify.ActionReject:          "reject",
		wgverify.Action(99):            "unknown",
	}
	for action, want := range cases {
		if got := action.String(); got != want {
			t.Fatalf("action %d string = %q want %q", action, got, want)
		}
	}
}
