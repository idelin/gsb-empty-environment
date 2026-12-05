package aceoscore

import (
	"bytes"
	"encoding/hex"
	"errors"
	"testing"
	"time"
)

func TestAuthzInfoEnvelopeLabelsRoundTrip(t *testing.T) {
	req := validRequest(buildCWT(t, defaultCWTSpec()))
	data := req.Encode()

	// The wire map must use the normative integer labels 1/40/43.
	decoded := mustDecode(t, data).(map[any]any)
	if _, ok := decoded[uint64(AceParamAccessToken)]; !ok {
		t.Fatal("missing access_token label 1")
	}
	if _, ok := decoded[uint64(AceParamNonce1)]; !ok {
		t.Fatal("missing nonce1 label 40")
	}
	if _, ok := decoded[uint64(AceParamClientRecipientID)]; !ok {
		t.Fatal("missing ace_client_recipientid label 43")
	}
	_, hasN2 := decoded[uint64(AceParamNonce2)]
	_, hasID2 := decoded[uint64(AceParamServerRecipientID)]
	if hasN2 || hasID2 {
		t.Fatal("request must not contain response labels")
	}

	got, err := DecodeAuthzInfoRequest(data)
	if err != nil {
		t.Fatalf("DecodeAuthzInfoRequest: %v", err)
	}
	if !bytes.Equal(got.AccessToken, req.AccessToken) ||
		!bytes.Equal(got.Nonce1, rfcExampleN1) ||
		!bytes.Equal(got.ClientRecipientID, []byte{0x11}) {
		t.Fatalf("request round trip mismatch: %+v", got)
	}

	resp := &AuthzInfoResponse{Nonce2: bytes.Repeat([]byte{0x77}, 8), ServerRecipientID: []byte{0x22}}
	rd := resp.Encode()
	rm := mustDecode(t, rd).(map[any]any)
	if _, ok := rm[uint64(AceParamNonce2)]; !ok {
		t.Fatal("missing nonce2 label 42")
	}
	if _, ok := rm[uint64(AceParamServerRecipientID)]; !ok {
		t.Fatal("missing ace_server_recipientid label 44")
	}
	rgot, err := DecodeAuthzInfoResponse(rd)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(rgot.Nonce2, resp.Nonce2) || !bytes.Equal(rgot.ServerRecipientID, resp.ServerRecipientID) {
		t.Fatalf("response round trip mismatch: %+v", rgot)
	}
}

func TestAuthzInfoEnvelopeAcceptsTextKeys(t *testing.T) {
	m := map[any]any{
		"access_token":           []byte{0x83, 0x01},
		"nonce1":                 bytes.Repeat([]byte{0x01}, 8),
		"ace_client_recipientid": []byte{0x13},
	}
	data := mustEncode(t, m)
	req, err := DecodeAuthzInfoRequest(data)
	if err != nil {
		t.Fatal(err)
	}
	if len(req.Nonce1) != 8 || req.ClientRecipientID[0] != 0x13 || len(req.AccessToken) != 2 {
		t.Fatalf("text-key decode failed: %+v", req)
	}
}

func TestNonceAndIDValidation(t *testing.T) {
	if err := ValidateNonce(nil, MinNonceLength); !errors.Is(err, ErrNonceInvalid) {
		t.Fatalf("empty nonce: %v", err)
	}
	if err := ValidateNonce([]byte{1, 2, 3}, MinNonceLength); !errors.Is(err, ErrNonceInvalid) {
		t.Fatalf("short nonce: %v", err)
	}
	if err := ValidateNonce(bytes.Repeat([]byte{1}, 8), MinNonceLength); err != nil {
		t.Fatalf("8-byte nonce should pass: %v", err)
	}
	if err := ValidateNegotiatedID(nil); !errors.Is(err, ErrRecipientIDConflict) {
		t.Fatalf("empty id: %v", err)
	}
	if err := ValidateNegotiatedID(bytes.Repeat([]byte{1}, MaxNegotiatedIDLength+1)); err == nil {
		t.Fatal("oversized id must fail")
	}
}

func TestGatewayEstablishFullFlow(t *testing.T) {
	gw := newTestGateway(t, nil)
	token := buildCWT(t, defaultCWTSpec())
	req := validRequest(token)
	resp, ctx := establishOK(t, gw, req)

	if !bytes.Equal(resp.Nonce2, bytes.Repeat([]byte{0x77}, 8)) {
		t.Fatalf("N2 = %x", resp.Nonce2)
	}
	if !bytes.Equal(resp.ServerRecipientID, []byte{0x22}) {
		t.Fatalf("ID2 = %x", resp.ServerRecipientID)
	}
	if !bytes.Equal(ctx.Nonce1, rfcExampleN1) || !bytes.Equal(ctx.Nonce2, resp.Nonce2) {
		t.Fatal("nonces not bound to context")
	}
	wantSalt := CombineMasterSalt(testMaterialMap()[uint64(OSMatLabelSalt)].([]byte), rfcExampleN1, resp.Nonce2)
	if !bytes.Equal(ctx.MasterSalt, wantSalt) {
		t.Fatalf("MasterSalt = %x want %x", ctx.MasterSalt, wantSalt)
	}
	if !bytes.Equal(ctx.SenderID, []byte{0x11}) { // ID1
		t.Fatalf("RS SenderID = ID1 should be 0x11, got %x", ctx.SenderID)
	}
	if !bytes.Equal(ctx.RecipientID, []byte{0x22}) { // ID2
		t.Fatalf("RS RecipientID = ID2 should be 0x22, got %x", ctx.RecipientID)
	}
	if len(ctx.SenderKey) != 16 || len(ctx.RecipientKey) != 16 || len(ctx.CommonIV) != 13 {
		t.Fatalf("derived lengths wrong: %d/%d/%d", len(ctx.SenderKey), len(ctx.RecipientKey), len(ctx.CommonIV))
	}
	if ctx.Scope != "temperature_h firmware_p" || len(ctx.Scopes) != 2 {
		t.Fatalf("scope binding wrong: %q", ctx.Scope)
	}
	if !ctx.ExpiresAt.Equal(testNow.Add(time.Hour)) {
		t.Fatalf("expiry binding = %v", ctx.ExpiresAt)
	}
	if ctx.Replay == nil || ctx.Replay.Size() != 16 {
		t.Fatal("replay window not attached")
	}
	if gw.Registry().Len() != 1 {
		t.Fatalf("registry len = %d", gw.Registry().Len())
	}
	// Lookup by incoming kid (ID2) resolves the context.
	got, ok := gw.Registry().ByRecipientID([]byte{0x22})
	if !ok || got.Key != ctx.Key {
		t.Fatal("registry ByRecipientID(ID2) failed")
	}

	// Encoded payload path returns a decodable response.
	payload, c2, err := gw.HandleAuthzInfoPayload(req.Encode())
	// Note: same CTI -> CTI replay; use a fresh token for the payload path.
	_ = payload
	_ = c2
	if err == nil {
		t.Fatal("re-submitting same CTI must be rejected")
	}
	requireErrorCode(t, err, ErrCTIReplay)
}

func TestGatewayPayloadPathFreshToken(t *testing.T) {
	gw := newTestGateway(t, nil)
	spec := defaultCWTSpec()
	spec.CTI = []byte("fresh-cti-0002")
	req := validRequest(buildCWT(t, spec))
	payload, ctx, err := gw.HandleAuthzInfoPayload(req.Encode())
	if err != nil {
		t.Fatalf("HandleAuthzInfoPayload: %v", err)
	}
	resp, err := DecodeAuthzInfoResponse(payload)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(resp.ServerRecipientID, []byte{0x22}) || ctx.Key != hex.EncodeToString(spec.CTI) {
		t.Fatal("payload path context/response mismatch")
	}
}

func TestGatewayRejectsMalformedRequest(t *testing.T) {
	gw := newTestGateway(t, nil)

	if _, _, err := gw.Establish(nil); !errors.Is(err, ErrMalformedToken) {
		t.Fatalf("nil req: %v", err)
	}
	if _, _, err := gw.Establish(&AuthzInfoRequest{}); !errors.Is(err, ErrMalformedToken) {
		t.Fatalf("empty req: %v", err)
	}
	badN1 := validRequest(buildCWT(t, defaultCWTSpec()))
	badN1.Nonce1 = []byte{1, 2, 3}
	if _, _, err := gw.Establish(badN1); !errors.Is(err, ErrNonceInvalid) {
		t.Fatalf("short N1: %v", err)
	}
	badID := validRequest(buildCWT(t, defaultCWTSpec()))
	badID.ClientRecipientID = nil
	if _, _, err := gw.Establish(badID); !errors.Is(err, ErrRecipientIDConflict) {
		t.Fatalf("empty ID1: %v", err)
	}
	if _, _, err := gw.HandleAuthzInfoPayload([]byte{0x01, 0x02}); !errors.Is(err, ErrCBOR) {
		t.Fatalf("garbage payload: %v", err)
	}
}

func TestInjectedCOSEProtectorEndToEnd(t *testing.T) {
	key := []byte("shared-hmac-key-for-cwt-test!!")
	spec := defaultCWTSpec()
	claimsCBOR := buildCWT(t, spec)
	signed, err := SignCOSESign1HMAC(claimsCBOR, key, COSEAlgHMAC256256)
	if err != nil {
		t.Fatal(err)
	}

	gw := newTestGateway(t, func(cfg *GatewayConfig) {
		cfg.Protector = &HMACCOSEProtector{Key: key, Alg: COSEAlgHMAC256256}
		cfg.CTIStore = newClockedCTI()
	})
	req := validRequest(signed)
	_, ctx := establishOK(t, gw, req)
	if ctx.ClientSubject != "client-0001" {
		t.Fatalf("COSE-protected token claims not extracted: %s", ctx.ClientSubject)
	}

	// Wrong key must fail at the injection boundary.
	badGW := newTestGateway(t, func(cfg *GatewayConfig) {
		cfg.Protector = &HMACCOSEProtector{Key: []byte("wrong-key"), Alg: COSEAlgHMAC256256}
		cfg.CTIStore = newClockedCTI()
	})
	_, _, err = badGW.Establish(validRequest(signed))
	requireErrorCode(t, err, ErrTokenProtector)

	// A custom protector that records the call is honored.
	called := false
	custom := protectorFunc(func(token []byte) ([]byte, error) {
		called = true
		return claimsCBOR, nil
	})
	gw3 := newTestGateway(t, func(cfg *GatewayConfig) {
		cfg.Protector = custom
		cfg.CTIStore = newClockedCTI()
	})
	_, _, err = gw3.Establish(validRequest([]byte("opaque-token-bytes")))
	if err != nil {
		t.Fatalf("custom protector: %v", err)
	}
	if !called {
		t.Fatal("injected protector was not invoked")
	}
}

type protectorFunc func([]byte) ([]byte, error)

func (f protectorFunc) UnprotectCWT(token []byte) ([]byte, error) { return f(token) }

func newClockedCTI() *MemoryCTIStore {
	s := NewMemoryCTIStore()
	s.SetClock(testClock())
	return s
}
