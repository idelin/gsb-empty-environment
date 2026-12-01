package wgverify_test

import (
	"errors"
	"testing"

	"formal.local/w02-a0d9cfa0d3"
)

func TestParseFourFrameTypes(t *testing.T) {
	pub := testStaticPub()
	ts := taiAt(testTime(), 0)
	src := testSource()
	salt := [32]byte{1, 2, 3}
	cookie := wgverify.DeriveCookie(salt[:], src)

	t.Run("Type1 Initiation 148", func(t *testing.T) {
		frame := sealedInitiation(t, pub, ts, cookie[:])
		pkt, err := wgverify.ParseFrame(frame)
		if err != nil {
			t.Fatalf("ParseFrame: %v", err)
		}
		if pkt.Type != wgverify.FrameTypeInitiation {
			t.Fatalf("type = %d", pkt.Type)
		}
		if len(pkt.Raw) != wgverify.InitiationSize {
			t.Fatalf("len = %d", len(pkt.Raw))
		}
		in := pkt.Initiation
		if in == nil {
			t.Fatal("nil Initiation view")
		}
		if got := in.SenderIndex(); got != 0x11223344 {
			t.Fatalf("sender index = %#x", got)
		}
		if eph := in.EphemeralPub(); eph[0] != 0x80 || eph[31] != 0x9f {
			t.Fatalf("ephemeral pattern wrong: first=%#x last=%#x", eph[0], eph[31])
		}
		gotTS, err := in.TAI64N()
		if err != nil {
			t.Fatal(err)
		}
		if gotTS != ts {
			t.Fatalf("tai = %+v want %+v", gotTS, ts)
		}
		if mac := in.MAC1(); mac == [16]byte{} {
			t.Fatal("mac1 not populated")
		}
		if mac := in.MAC2(); mac == [16]byte{} {
			t.Fatal("mac2 not populated")
		}
	})

	t.Run("Type2 Response 92", func(t *testing.T) {
		frame := sealedResponse(t, pub, cookie[:])
		pkt, err := wgverify.ParseFrame(frame)
		if err != nil {
			t.Fatalf("ParseFrame: %v", err)
		}
		if pkt.Type != wgverify.FrameTypeResponse || len(pkt.Raw) != wgverify.ResponseSize {
			t.Fatalf("unexpected packet type=%d len=%d", pkt.Type, len(pkt.Raw))
		}
		if pkt.Response.SenderIndex() != 0x22334455 || pkt.Response.ReceiverIndex() != 0x11223344 {
			t.Fatalf("indices wrong: sender=%#x receiver=%#x", pkt.Response.SenderIndex(), pkt.Response.ReceiverIndex())
		}
		if len(pkt.Response.EncryptedNothing()) != 16 {
			t.Fatal("encrypted-nothing field must be 16 bytes")
		}
	})

	t.Run("Type3 CookieReply 64", func(t *testing.T) {
		var nonce [24]byte
		for i := range nonce {
			nonce[i] = byte(0x30 + i)
		}
		reply := cookieReplyFrame(0x11223344, nonce, cookie)
		pkt, err := wgverify.ParseFrame(reply)
		if err != nil {
			t.Fatalf("ParseFrame: %v", err)
		}
		if pkt.Type != wgverify.FrameTypeCookieReply || len(pkt.Raw) != wgverify.CookieReplySize {
			t.Fatalf("type=%d len=%d", pkt.Type, len(pkt.Raw))
		}
		cr := pkt.CookieReply
		if cr.ReceiverIndex() != 0x11223344 {
			t.Fatalf("receiver index = %#x", cr.ReceiverIndex())
		}
		if got := cr.Nonce(); got != nonce {
			t.Fatal("nonce mismatch")
		}
		if got := cr.CookieToken(); got != cookie {
			t.Fatal("cookie token mismatch")
		}
	})

	t.Run("Type4 Transport variable aligned", func(t *testing.T) {
		for _, payloadLen := range []int{16, 32, 48, 128} {
			frame := transportFrame(0xAA000001, uint64(payloadLen/16), alignedPayload(payloadLen))
			pkt, err := wgverify.ParseFrame(frame)
			if err != nil {
				t.Fatalf("payloadLen=%d ParseFrame: %v", payloadLen, err)
			}
			if pkt.Type != wgverify.FrameTypeTransport {
				t.Fatalf("payloadLen=%d type=%d", payloadLen, pkt.Type)
			}
			tr := pkt.Transport
			if tr.ReceiverIndex() != 0xAA000001 {
				t.Fatal("receiver index mismatch")
			}
			if tr.Counter() != uint64(payloadLen/16) {
				t.Fatalf("counter = %d", tr.Counter())
			}
			if len(tr.Ciphertext()) != payloadLen {
				t.Fatalf("ciphertext len = %d want %d", len(tr.Ciphertext()), payloadLen)
			}
		}
	})
}

func TestReservedZeroMustBeZero(t *testing.T) {
	makeFrames := func() map[string][]byte {
		pub := testStaticPub()
		return map[string][]byte{
			"initiation":  sealedInitiation(t, pub, taiAt(testTime(), 0), nil),
			"response":    sealedResponse(t, pub, nil),
			"cookieReply": cookieReplyFrame(1, [24]byte{}, [32]byte{}),
			"transport":   transportFrame(1, 0, alignedPayload(16)),
		}
	}

	for name, frame := range makeFrames() {
		for _, offset := range []int{1, 2, 3} {
			t.Run(name+"-reserved-byte-"+string(rune('0'+offset)), func(t *testing.T) {
				bad := cloneBytes(frame)
				bad[offset] |= 0x01
				_, err := wgverify.ParseFrame(bad)
				if !errors.Is(err, wgverify.ErrReservedNotZero) {
					t.Fatalf("offset %d: err = %v, want ErrReservedNotZero", offset, err)
				}
			})
		}
	}
}

func TestUnknownTypeRejected(t *testing.T) {
	for _, typ := range []byte{0, 5, 6, 9, 0xff} {
		frame := make([]byte, wgverify.InitiationSize)
		frame[0] = typ
		_, err := wgverify.ParseFrame(frame)
		if !errors.Is(err, wgverify.ErrUnknownFrameType) {
			t.Fatalf("type 0x%02x: err = %v, want ErrUnknownFrameType", typ, err)
		}
	}
}

func TestNonCanonicalLengthsRejected(t *testing.T) {
	cases := []struct {
		name string
		base []byte
		want error
	}{
		{"init-147", initiationBase()[:wgverify.InitiationSize-1], wgverify.ErrFrameLength},
		{"init-149", append(initiationBase(), 0), wgverify.ErrFrameLength},
		{"resp-91", responseBase()[:wgverify.ResponseSize-1], wgverify.ErrFrameLength},
		{"resp-93", append(responseBase(), 0), wgverify.ErrFrameLength},
		{"cookie-63", cookieReplyFrame(1, [24]byte{}, [32]byte{})[:wgverify.CookieReplySize-1], wgverify.ErrFrameLength},
		{"cookie-65", append(cookieReplyFrame(1, [24]byte{}, [32]byte{}), 0), wgverify.ErrFrameLength},
		{"transport-16", transportFrame(1, 0, nil), wgverify.ErrFrameLength},
		{"transport-24", transportFrame(1, 0, make([]byte, 8)), wgverify.ErrFrameLength},
		{"transport-31", transportFrame(1, 0, make([]byte, 15)), wgverify.ErrFrameLength},
		{"transport-misalign-33", transportFrame(1, 0, make([]byte, 17)), wgverify.ErrCiphertextAlignment},
		{"transport-48-aligned", transportFrame(1, 0, make([]byte, 32)), nil}, // ciphertext 32 aligned
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, err := wgverify.ParseFrame(tc.base)
			if tc.want == nil {
				if err != nil {
					t.Fatalf("unexpected error: %v", err)
				}
				return
			}
			if !errors.Is(err, tc.want) {
				t.Fatalf("err = %v, want %v", err, tc.want)
			}
		})
	}

	t.Run("too-short-header", func(t *testing.T) {
		for _, n := range []int{0, 1, 2, 3} {
			_, err := wgverify.ParseFrame(make([]byte, n))
			if !errors.Is(err, wgverify.ErrFrameTooShort) {
				t.Fatalf("n=%d err=%v want ErrFrameTooShort", n, err)
			}
		}
	})
}

func TestTAI64NDecodeEncode(t *testing.T) {
	ts := wgverify.TAI64N{Seconds: 0x4000000000000000 + 1700000000, Nanoseconds: 987654321}
	encoded := wgverify.EncodeTAI64N(ts)
	decoded, err := wgverify.DecodeTAI64N(encoded[:])
	if err != nil {
		t.Fatal(err)
	}
	if decoded != ts {
		t.Fatalf("roundtrip mismatch: %+v vs %+v", decoded, ts)
	}
	if _, err := wgverify.DecodeTAI64N(encoded[:11]); !errors.Is(err, wgverify.ErrTAI64NLength) {
		t.Fatalf("11 bytes err=%v want ErrTAI64NLength", err)
	}
	if _, err := wgverify.DecodeTAI64N(append(encoded[:], 0)); !errors.Is(err, wgverify.ErrTAI64NLength) {
		t.Fatalf("13 bytes err=%v want ErrTAI64NLength", err)
	}
}

func TestFrameTypeName(t *testing.T) {
	names := map[wgverify.FrameType]string{
		wgverify.FrameTypeInitiation:  "Handshake Initiation",
		wgverify.FrameTypeResponse:    "Handshake Response",
		wgverify.FrameTypeCookieReply: "Cookie Reply",
		wgverify.FrameTypeTransport:   "Transport Data",
	}
	for typ, want := range names {
		if got := wgverify.FrameTypeName(typ); got != want {
			t.Fatalf("type %d name = %q want %q", typ, got, want)
		}
	}
}
