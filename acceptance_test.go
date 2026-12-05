package aceoscore

import (
	"bytes"
	"errors"
	"testing"
	"time"
)

// mutableClock lets tests advance the gateway clock deterministically.
type mutableClock struct{ t time.Time }

func (c *mutableClock) now() time.Time { return c.t }

func TestAcceptance_FullCWTAndN1N2Derivation(t *testing.T) {
	gw := newTestGateway(t, nil)
	spec := defaultCWTSpec()
	token := buildCWT(t, spec)
	req := validRequest(token)
	resp, ctx := establishOK(t, gw, req)

	// Response carries N2 and ID2 under the RFC 9203 labels.
	if len(resp.Nonce2) != MinNonceLength {
		t.Fatalf("N2 length = %d", len(resp.Nonce2))
	}
	if !bytes.Equal(resp.ServerRecipientID, []byte{0x22}) {
		t.Fatalf("ID2 = %x", resp.ServerRecipientID)
	}
	// The derived context matches an independent derivation from the same
	// RFC 9203 salt composition and RFC 8613 info layout.
	mat := spec.Material
	inputSalt := mat[uint64(OSMatLabelSalt)].([]byte)
	wantSalt := CombineMasterSalt(inputSalt, rfcExampleN1, resp.Nonce2)
	secrets, err := DeriveSecrets(ctx.Material, wantSalt, []byte{0x11}, []byte{0x22})
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(ctx.SenderKey, secrets.SenderKey) ||
		!bytes.Equal(ctx.RecipientKey, secrets.RecipientKey) ||
		!bytes.Equal(ctx.CommonIV, secrets.CommonIV) {
		t.Fatal("context keys do not match independent RFC derivation")
	}
	// Scope and expiry are strongly bound.
	if err := ctx.Authorize("temperature_h", testNow); err != nil {
		t.Fatalf("granted scope should authorize: %v", err)
	}
	if err := ctx.Authorize("firmware_p", testNow); err != nil {
		t.Fatalf("firmware_p is granted by the fixture scope: %v", err)
	}
}

func TestAcceptance_CrossAudienceTokenIntercepted(t *testing.T) {
	gw := newTestGateway(t, nil)
	spec := defaultCWTSpec()
	spec.Audience = "https://other-rs.example"
	req := validRequest(buildCWT(t, spec))
	_, _, err := gw.Establish(req)
	requireErrorCode(t, err, ErrAudienceMismatch)
	if gw.Registry().Len() != 0 {
		t.Fatal("no context may be registered for a cross-audience token")
	}
}

func TestAcceptance_ExpiredAndNotBeforeTokensRejected(t *testing.T) {
	// Expired token.
	gw := newTestGateway(t, nil)
	expired := defaultCWTSpec()
	expired.ExpOffset = -time.Second
	_, _, err := gw.Establish(validRequest(buildCWT(t, expired)))
	requireErrorCode(t, err, ErrTokenExpired)

	// Not-yet-valid token.
	gw2 := newTestGateway(t, nil)
	nbf := defaultCWTSpec()
	nbf.CTI = []byte("cti-nbf")
	nbf.NbfOffset = time.Hour
	_, _, err = gw2.Establish(validRequest(buildCWT(t, nbf)))
	requireErrorCode(t, err, ErrTokenNotYetValid)
}

func TestAcceptance_DuplicateRecipientIDCollisionProtection(t *testing.T) {
	t.Run("sender equals recipient inside context", func(t *testing.T) {
		gw := newTestGateway(t, func(cfg *GatewayConfig) {
			cfg.Generator = scriptedGenerator{n2: bytes.Repeat([]byte{0x77}, 8), id2: []byte{0x11}}
		})
		req := validRequest(buildCWT(t, defaultCWTSpec())) // ID1 = 0x11
		_, _, err := gw.Establish(req)
		requireErrorCode(t, err, ErrRecipientIDConflict)
		if gw.Registry().Len() != 0 {
			t.Fatal("conflicting context must not be registered")
		}
	})

	t.Run("cross-client ID2 collision rejected", func(t *testing.T) {
		gw := newTestGateway(t, nil) // deterministic ID2 = 0x22
		_, ctxA := establishOK(t, gw, validRequest(buildCWT(t, defaultCWTSpec())))
		if !bytes.Equal(ctxA.RecipientID, []byte{0x22}) {
			t.Fatalf("ctxA ID2 = %x", ctxA.RecipientID)
		}

		specB := defaultCWTSpec()
		specB.CTI = []byte("cti-client-B")
		specB.Subject = "client-0002"
		reqB := validRequest(buildCWT(t, specB))
		reqB.ClientRecipientID = []byte{0x12}
		_, _, err := gw.Establish(reqB)
		requireErrorCode(t, err, ErrRecipientIDCollision)
		if gw.Registry().Len() != 1 {
			t.Fatal("colliding second context must not be registered")
		}
	})

	t.Run("cross-client ID1 collision rejected", func(t *testing.T) {
		gwA := newTestGateway(t, nil) // ID1=0x11 -> ID2=0x22
		establishOK(t, gwA, validRequest(buildCWT(t, defaultCWTSpec())))

		gwB := newTestGateway(t, func(cfg *GatewayConfig) {
			cfg.Registry = gwA.Registry()
			cfg.Generator = scriptedGenerator{n2: bytes.Repeat([]byte{0x77}, 8), id2: []byte{0x23}}
		})
		specB := defaultCWTSpec()
		specB.CTI = []byte("cti-client-B")
		reqB := validRequest(buildCWT(t, specB))
		reqB.ClientRecipientID = []byte{0x11} // reuses A's RS Sender ID
		_, _, err := gwB.Establish(reqB)
		requireErrorCode(t, err, ErrRecipientIDCollision)
	})

	t.Run("negotiation retries past colliding ID2", func(t *testing.T) {
		gw := newTestGateway(t, nil)
		establishOK(t, gw, validRequest(buildCWT(t, defaultCWTSpec()))) // occupies 0x22

		gw.gen = &queueGenerator{
			n2:      bytes.Repeat([]byte{0x77}, 8),
			idQueue: [][]byte{{0x22}, {0x24}},
		}
		specB := defaultCWTSpec()
		specB.CTI = []byte("cti-client-B")
		reqB := validRequest(buildCWT(t, specB))
		reqB.ClientRecipientID = []byte{0x12}
		respB, ctxB := establishOK(t, gw, reqB)
		if !bytes.Equal(ctxB.RecipientID, []byte{0x24}) ||
			!bytes.Equal(respB.ServerRecipientID, []byte{0x24}) {
			t.Fatalf("expected retried ID2 0x24, got ctx=%x resp=%x", ctxB.RecipientID, respB.ServerRecipientID)
		}
		if gw.Registry().Len() != 2 {
			t.Fatalf("registry len = %d, want 2", gw.Registry().Len())
		}
	})
}

func TestAcceptance_ScopePrivilegeEnforcement(t *testing.T) {
	gw := newTestGateway(t, nil)
	spec := defaultCWTSpec()
	spec.Scope = "temperature_h" // narrow scope
	_, ctx := establishOK(t, gw, validRequest(buildCWT(t, spec)))

	// Granted scope works.
	if err := ctx.Authorize("temperature_h", testNow); err != nil {
		t.Fatalf("granted scope denied: %v", err)
	}
	// Ungranted scope is blocked at the context binding.
	if err := ctx.Authorize("firmware_p", testNow); !errors.Is(err, ErrScopeDenied) {
		t.Fatalf("firmware_p: expected ErrScopeDenied, got %v", err)
	}
	if err := ctx.Authorize("admin", testNow); !errors.Is(err, ErrScopeDenied) {
		t.Fatalf("admin: expected ErrScopeDenied, got %v", err)
	}

	// Gateway guard blocks the request before consuming its Partial IV.
	piv0 := EncodePartialIV(0)
	err := guardErr(gw, []byte{0x22}, piv0, "firmware_p")
	requireErrorCode(t, err, ErrScopeDenied)
	if ctx.Replay.Contains(0) {
		t.Fatal("denied request must not consume the Partial IV")
	}
	// Same Partial IV with an authorized scope is then accepted.
	if err := guardErr(gw, []byte{0x22}, piv0, "temperature_h"); err != nil {
		t.Fatalf("authorized request: %v", err)
	}
	// Replaying the consumed PIV is rejected.
	err = guardErr(gw, []byte{0x22}, piv0, "temperature_h")
	requireErrorCode(t, err, ErrReplay)
}

func TestAcceptance_SlidingWindowReplayAndBoundary(t *testing.T) {
	gw := newTestGateway(t, nil) // window size 16
	establishOK(t, gw, validRequest(buildCWT(t, defaultCWTSpec())))

	// Consume a run of sequence numbers through the request guard.
	for seq := uint64(0); seq < 16; seq++ {
		if err := guardErr(gw, []byte{0x22}, EncodePartialIV(seq), "temperature_h"); err != nil {
			t.Fatalf("seq %d first use: %v", seq, err)
		}
	}
	// Exact replay inside the window.
	requireErrorCode(t, guardErr(gw, []byte{0x22}, EncodePartialIV(0), "temperature_h"), ErrReplay)

	// Slide past the window edge: seq 16 advances the high-water mark.
	if err := guardErr(gw, []byte{0x22}, EncodePartialIV(16), "temperature_h"); err != nil {
		t.Fatalf("seq 16: %v", err)
	}
	// seq 0 is now outside the window.
	requireErrorCode(t, guardErr(gw, []byte{0x22}, EncodePartialIV(0), "temperature_h"), ErrOutsideWindow)
	// seq 1 remains inside [1,16] and consumed -> replay.
	requireErrorCode(t, guardErr(gw, []byte{0x22}, EncodePartialIV(1), "temperature_h"), ErrReplay)

	// Window lookup uses the client Sender ID = ID2; unknown kid is rejected.
	err := guardErr(gw, []byte{0x99}, EncodePartialIV(17), "temperature_h")
	requireErrorCode(t, err, ErrContextNotFound)
}

func TestAcceptance_WindowWordWrapBoundary(t *testing.T) {
	// A 65-wide window spans two bitmap words; verify cross-word sliding and
	// the uint64 Partial IV encoding boundary.
	w := NewReplayWindow(65)
	for seq := uint64(0); seq < 65; seq++ {
		if err := w.Accept(seq); err != nil {
			t.Fatalf("seed %d: %v", seq, err)
		}
	}
	if err := w.Accept(65); err != nil {
		t.Fatalf("advance: %v", err)
	}
	if !errors.Is(w.Accept(1), ErrReplay) {
		t.Fatal("cross-word shifted bit must still be a replay")
	}
	if !errors.Is(w.Accept(0), ErrOutsideWindow) {
		t.Fatal("edge sequence must fall outside after slide")
	}

	// Maximum uint64 sequence round-trips through the Partial IV codec.
	maxSeq := uint64(^uint64(0))
	piv := EncodePartialIV(maxSeq)
	if len(piv) != 8 {
		t.Fatalf("max PIV length = %d", len(piv))
	}
	got, err := DecodePartialIV(piv)
	if err != nil || got != maxSeq {
		t.Fatalf("max sequence wrap boundary: got=%d err=%v", got, err)
	}
}

func TestAcceptance_ExpiryAndRevocationInvalidateContext(t *testing.T) {
	clk := &mutableClock{t: testNow}
	gw := newTestGateway(t, func(cfg *GatewayConfig) {
		cfg.Clock = clk.now
	})
	spec := defaultCWTSpec()
	_, ctx := establishOK(t, gw, validRequest(buildCWT(t, spec)))
	cti := spec.CTI

	// Advance past the token exp (testNow + 1h).
	clk.t = testNow.Add(2 * time.Hour)
	if ctx.State(clk.t) != ContextExpired {
		t.Fatalf("state = %s, want expired", ctx.State(clk.t))
	}
	if err := ctx.Authorize("temperature_h", clk.t); !errors.Is(err, ErrContextExpired) {
		t.Fatalf("expired context authorize: %v", err)
	}
	removed := gw.SweepExpiredContexts()
	if removed != 1 || gw.Registry().Len() != 0 {
		t.Fatalf("sweep removed=%d len=%d", removed, gw.Registry().Len())
	}
	if _, ok := gw.Registry().ByCTI(cti); ok {
		t.Fatal("expired context must be removed from registry")
	}

	// Revocation path on a fresh context.
	clk.t = testNow
	spec2 := defaultCWTSpec()
	spec2.CTI = []byte("cti-revoke-me")
	_, ctx2 := establishOK(t, gw, validRequest(buildCWT(t, spec2)))
	if err := gw.RevokeToken(spec2.CTI); err != nil {
		t.Fatalf("RevokeToken: %v", err)
	}
	if ctx2.State(testNow) != ContextRevoked {
		t.Fatal("context must be immediately revoked")
	}
	if err := ctx2.Authorize("temperature_h", testNow); !errors.Is(err, ErrContextRevoked) {
		t.Fatalf("revoked context authorize: %v", err)
	}
	if _, ok := gw.Registry().ByCTI(spec2.CTI); ok {
		t.Fatal("revoked context must leave registry indexes")
	}
	// The CTI is also blocked in the store.
	requireErrorCode(t, gw.CTIStore().Consume(spec2.CTI, testNow.Add(time.Hour)), ErrCTIReplay)
}

func TestAcceptance_CTIReplayAcrossSubmissions(t *testing.T) {
	gw := newTestGateway(t, nil)
	req := validRequest(buildCWT(t, defaultCWTSpec()))
	establishOK(t, gw, req)
	// Same token bytes and same CTI submitted again.
	_, _, err := gw.Establish(req)
	requireErrorCode(t, err, ErrCTIReplay)
	if gw.Registry().Len() != 1 {
		t.Fatal("replayed token must not create a second context")
	}
}

func TestAcceptance_TwoClientsIndependentWindowsAndKeys(t *testing.T) {
	gw := newTestGateway(t, nil)
	gw.gen = &queueGenerator{
		n2:      bytes.Repeat([]byte{0x77}, 8),
		n2Queue: [][]byte{bytes.Repeat([]byte{0x77}, 8), bytes.Repeat([]byte{0x88}, 8)},
		idQueue: [][]byte{{0x21}, {0x22}},
	}
	specA := defaultCWTSpec()
	specA.CTI = []byte("cti-client-A")
	reqA := validRequest(buildCWT(t, specA))
	reqA.ClientRecipientID = []byte{0x11}
	_, ctxA := establishOK(t, gw, reqA)

	specB := defaultCWTSpec()
	specB.CTI = []byte("cti-client-B")
	specB.Subject = "client-0002"
	reqB := validRequest(buildCWT(t, specB))
	reqB.ClientRecipientID = []byte{0x12}
	reqB.Nonce1 = []byte{0x02, 0x8a, 0x27, 0x8f, 0x7f, 0xfa, 0xab, 0x56}
	_, ctxB := establishOK(t, gw, reqB)

	if bytes.Equal(ctxA.SenderKey, ctxB.SenderKey) || bytes.Equal(ctxA.CommonIV, ctxB.CommonIV) {
		t.Fatal("distinct clients must get distinct derived secrets")
	}
	// Each client's PIV space is independent: PIV 0 is fresh in both.
	if err := guardErr(gw, []byte{0x21}, EncodePartialIV(0), "temperature_h"); err != nil {
		t.Fatalf("client A PIV0: %v", err)
	}
	if err := guardErr(gw, []byte{0x22}, EncodePartialIV(0), "temperature_h"); err != nil {
		t.Fatalf("client B PIV0: %v", err)
	}
	// Cross-kid routing must not mix windows.
	if err := guardErr(gw, []byte{0x21}, EncodePartialIV(0), "temperature_h"); !errors.Is(err, ErrReplay) {
		t.Fatal("client A PIV0 replay must hit A window")
	}
}
