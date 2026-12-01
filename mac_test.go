package wgverify_test

import (
	"errors"
	"net"
	"testing"
	"time"

	"formal.local/w02-a0d9cfa0d3"
)

func TestMAC1ConstructionAndVerification(t *testing.T) {
	pub := testStaticPub()
	ts := taiAt(testTime(), 0)

	// Independent derivation of mac1_key from the prescribed formula.
	wantKey := wgverify.BLAKE2s256([]byte("mac1----"), pub[:])
	if gotKey := wgverify.MAC1Key(pub[:]); gotKey != wantKey {
		t.Fatal("MAC1Key does not match BLAKE2s-256('mac1----' || pub)")
	}

	t.Run("Type1", func(t *testing.T) {
		frame := initiationBase()
		putInitiationTAI(frame, ts)

		wantMAC, err := wgverify.BLAKE2s128Keyed(wantKey[:], frame[:wgverify.InitiationMAC1Offset])
		if err != nil {
			t.Fatal(err)
		}
		if got := wgverify.ComputeMAC1(frame, pub[:]); got != wantMAC {
			t.Fatal("ComputeMAC1 does not match independent BLAKE2s-128 keyed calculation")
		}

		sealInitiationMAC1(frame, pub[:])
		if field := frame[wgverify.InitiationMAC1Offset : wgverify.InitiationMAC1Offset+16]; string(field) != string(wantMAC[:]) {
			t.Fatal("MAC1 field was not written correctly")
		}
		if !wgverify.VerifyMAC1(frame, pub[:]) {
			t.Fatal("VerifyMAC1 rejected a valid MAC1")
		}

		// Any prefix mutation invalidates the MAC.
		tampered := cloneBytes(frame)
		tampered[wgverify.InitiationEphemeralOffset+5] ^= 0x01
		if wgverify.VerifyMAC1(tampered, pub[:]) {
			t.Fatal("VerifyMAC1 accepted a tampered ephemeral key")
		}
		tamperedSender := cloneBytes(frame)
		tamperedSender[wgverify.InitiationSenderIndexOffset] ^= 0xff
		if wgverify.VerifyMAC1(tamperedSender, pub[:]) {
			t.Fatal("VerifyMAC1 accepted a tampered sender index")
		}

		// Wrong static key.
		var otherPub [32]byte
		for i := range otherPub {
			otherPub[i] = byte(i)
		}
		if wgverify.VerifyMAC1(frame, otherPub[:]) {
			t.Fatal("VerifyMAC1 accepted with wrong peer static pub")
		}

		// Missing/zero MAC1.
		zeroed := cloneBytes(frame)
		for i := wgverify.InitiationMAC1Offset; i < wgverify.InitiationMAC1Offset+16; i++ {
			zeroed[i] = 0
		}
		if wgverify.VerifyMAC1(zeroed, pub[:]) {
			t.Fatal("VerifyMAC1 accepted an all-zero MAC1")
		}

		// Wrong length is never verifiable.
		if wgverify.VerifyMAC1(frame[:100], pub[:]) {
			t.Fatal("VerifyMAC1 accepted a truncated frame")
		}
		if wgverify.VerifyMAC1(frame, make([]byte, 31)) {
			t.Fatal("VerifyMAC1 accepted a 31-byte public key")
		}
	})

	t.Run("Type2", func(t *testing.T) {
		frame := responseBase()
		wantMAC, err := wgverify.BLAKE2s128Keyed(wantKey[:], frame[:wgverify.ResponseMAC1Offset])
		if err != nil {
			t.Fatal(err)
		}
		if got := wgverify.ComputeMAC1(frame, pub[:]); got != wantMAC {
			t.Fatal("Type2 ComputeMAC1 mismatch")
		}
		sealResponseMAC1(frame, pub[:])
		if !wgverify.VerifyMAC1(frame, pub[:]) {
			t.Fatal("VerifyMAC1 rejected valid Type2 MAC1")
		}
		bad := cloneBytes(frame)
		bad[wgverify.ResponseReceiverIndexOffset] ^= 0x01
		if wgverify.VerifyMAC1(bad, pub[:]) {
			t.Fatal("Type2 tamper accepted")
		}
	})
}

func TestMAC2ConstructionAndVerification(t *testing.T) {
	pub := testStaticPub()
	src := testSource()
	var salt [32]byte
	for i := range salt {
		salt[i] = byte(0x20 + i)
	}
	cookie := wgverify.DeriveCookie(salt[:], src)
	wantMAC2Key := wgverify.BLAKE2s256([]byte("mac2----"), cookie[:])

	t.Run("Type1", func(t *testing.T) {
		frame := initiationBase()
		putInitiationTAI(frame, taiAt(testTime(), 0))
		sealInitiationMAC1(frame, pub[:]) // MAC2 covers MAC1

		wantMAC, err := wgverify.BLAKE2s128Keyed(wantMAC2Key[:], frame[:wgverify.InitiationMAC2Offset])
		if err != nil {
			t.Fatal(err)
		}
		if got := wgverify.ComputeMAC2(frame, cookie[:]); got != wantMAC {
			t.Fatal("ComputeMAC2 does not match independent calculation")
		}
		sealInitiationMAC2(frame, cookie[:])
		if !wgverify.VerifyMAC2(frame, cookie[:]) {
			t.Fatal("VerifyMAC2 rejected valid MAC2")
		}

		// Different source IP -> different cookie -> MAC2 fails.
		otherSrc := wgverify.SourceEndpoint{IP: net.ParseIP("198.51.100.7"), Port: 51820}
		otherCookie := wgverify.DeriveCookie(salt[:], otherSrc)
		if wgverify.VerifyMAC2(frame, otherCookie[:]) {
			t.Fatal("VerifyMAC2 accepted cookie bound to another source IP")
		}

		// Tampered MAC2 field.
		bad := cloneBytes(frame)
		bad[wgverify.InitiationMAC2Offset+3] ^= 0x80
		if wgverify.VerifyMAC2(bad, cookie[:]) {
			t.Fatal("VerifyMAC2 accepted tampered MAC2")
		}

		// Tampering MAC1 changes the MAC2-covered prefix.
		tamperedMAC1 := cloneBytes(frame)
		tamperedMAC1[wgverify.InitiationMAC1Offset] ^= 0x01
		if wgverify.VerifyMAC2(tamperedMAC1, cookie[:]) {
			t.Fatal("VerifyMAC2 accepted frame whose MAC1 region changed")
		}
	})

	t.Run("Type2", func(t *testing.T) {
		frame := responseBase()
		sealResponseMAC1(frame, pub[:])
		sealResponseMAC2(frame, cookie[:])
		if !wgverify.VerifyMAC2(frame, cookie[:]) {
			t.Fatal("VerifyMAC2 rejected valid Type2 MAC2")
		}
	})
}

func TestCookieDerivationBindsSourceIP(t *testing.T) {
	var salt [32]byte
	for i := range salt {
		salt[i] = byte(i)
	}
	v4 := wgverify.SourceEndpoint{IP: net.ParseIP("203.0.113.42"), Port: 1}
	v4Mapped := wgverify.SourceEndpoint{IP: net.ParseIP("::ffff:203.0.113.42"), Port: 1}
	if wgverify.DeriveCookie(salt[:], v4) != wgverify.DeriveCookie(salt[:], v4Mapped) {
		t.Fatal("IPv4 and IPv4-mapped IPv6 must canonicalize to the same cookie")
	}
	otherIP := wgverify.SourceEndpoint{IP: net.ParseIP("203.0.113.43")}
	if wgverify.DeriveCookie(salt[:], v4) == wgverify.DeriveCookie(salt[:], otherIP) {
		t.Fatal("different source IPs produced the same cookie")
	}
	otherSalt := salt
	otherSalt[0] ^= 0xff
	if wgverify.DeriveCookie(salt[:], v4) == wgverify.DeriveCookie(otherSalt[:], v4) {
		t.Fatal("different salts produced the same cookie")
	}
}

func TestCookieAuthoritySaltRotation(t *testing.T) {
	secret := [32]byte{}
	for i := range secret {
		secret[i] = byte(0x70 + i)
	}
	clock := newFakeClock(testTime())
	auth := wgverify.NewCookieAuthority(
		wgverify.WithClock(clock.Now),
		wgverify.WithRotation(2*time.Minute),
		wgverify.WithInitialSalt(secret, clock.Now()),
	)
	if auth.Rotation() != 2*time.Minute {
		t.Fatalf("rotation = %s", auth.Rotation())
	}
	src := testSource()

	cookie0 := auth.CurrentCookie(src)
	if want := wgverify.DeriveCookie(secret[:], src); cookie0 != want {
		t.Fatal("initial cookie does not match the deterministic initial salt")
	}

	pub := testStaticPub()
	frame := sealedInitiation(t, pub, taiAt(testTime(), 0), cookie0[:])
	if !auth.VerifyMAC2(frame, src) {
		t.Fatal("MAC2 with current salt rejected at t0")
	}

	// Within the rotation window the original salt remains current.
	clock.Advance(119 * time.Second)
	if !auth.VerifyMAC2(frame, src) {
		t.Fatal("MAC2 rejected 119s after salt issuance")
	}

	// At exactly 2 minutes the salt rotates; the previous salt still verifies.
	clock.Advance(time.Second)
	if clock.Now().Sub(testTime()) != 120*time.Second {
		t.Fatal("clock setup wrong")
	}
	if !auth.VerifyMAC2(frame, src) {
		t.Fatal("MAC2 with previous-generation salt must still verify during grace")
	}
	newCookie := auth.CurrentCookie(src)
	if newCookie == cookie0 {
		t.Fatal("salt rotation did not change the current cookie")
	}
	newFrame := sealedInitiation(t, pub, taiAt(clock.Now(), 0), newCookie[:])
	if !auth.VerifyMAC2(newFrame, src) {
		t.Fatal("MAC2 with the new current salt rejected")
	}

	// After another full rotation the original salt is dropped.
	clock.Advance(2 * time.Minute)
	if auth.VerifyMAC2(frame, src) {
		t.Fatal("MAC2 with expired salt generation must be rejected")
	}
}

func TestCookieReplyChallengeFrame(t *testing.T) {
	clock := newFakeClock(testTime())
	var secret [32]byte
	for i := range secret {
		secret[i] = byte(0x90 + i)
	}
	auth := wgverify.NewCookieAuthority(
		wgverify.WithClock(clock.Now),
		wgverify.WithInitialSalt(secret, clock.Now()),
	)
	src := testSource()
	reply := auth.BuildCookieReply(0x76543210, src)

	pkt, err := wgverify.ParseFrame(reply)
	if err != nil {
		t.Fatalf("challenge is not a valid frame: %v", err)
	}
	if pkt.Type != wgverify.FrameTypeCookieReply || len(reply) != wgverify.CookieReplySize {
		t.Fatalf("challenge type=%d len=%d", pkt.Type, len(reply))
	}
	if pkt.CookieReply.ReceiverIndex() != 0x76543210 {
		t.Fatal("cookie reply must echo the challenged sender index")
	}
	wantCookie := auth.CurrentCookie(src)
	if pkt.CookieReply.CookieToken() != wantCookie {
		t.Fatal("cookie reply token does not carry the current source cookie")
	}
	nonce := pkt.CookieReply.Nonce()
	if nonce == [24]byte{} {
		t.Fatal("cookie reply nonce must be populated")
	}

	// The challenge frame itself must be rejected if a reserved byte is set.
	bad := cloneBytes(reply)
	bad[2] = 0x01
	if _, err := wgverify.ParseFrame(bad); !errors.Is(err, wgverify.ErrReservedNotZero) {
		t.Fatalf("reserved tamper err=%v", err)
	}
}
