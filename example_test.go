package aceoscore_test

import (
	"bytes"
	"errors"
	"fmt"
	"time"

	"formal.local/w06-177a86c8bc"
)

// ExampleGateway walks through a complete RS-side /authz-info exchange:
// build a CWT (in production this bytes come from the AS and are verified by
// the injected CWTProtector), establish the OSCORE context, guard a request
// with the Partial IV window, and revoke the token.
func ExampleGateway() {
	now := time.Date(2026, 12, 6, 0, 0, 0, 0, time.UTC)
	cti := []byte("smoke-cti-0001")
	material := map[any]any{
		uint64(0): []byte("material-smoke"),
		uint64(1): uint64(2),
		uint64(2): bytes.Repeat([]byte{0x4d}, 32),
		uint64(3): int64(-10), // HKDF-HMAC-SHA-256
		uint64(4): int64(10),  // AES-CCM-16-64-128
		uint64(5): []byte{1, 2, 3, 4, 5, 6, 7, 8},
		uint64(6): []byte{0x0a, 0x0b},
	}
	claims := map[any]any{
		uint64(1): "https://as.example",
		uint64(2): "smoke-client",
		uint64(3): "rs-edge.example",
		uint64(4): uint64(now.Add(time.Hour).Unix()),
		uint64(5): uint64(now.Add(-time.Minute).Unix()),
		uint64(6): uint64(now.Unix()),
		uint64(7): cti,
		uint64(9): "temperature_h",
		uint64(8): map[any]any{uint64(4): material},
	}
	token, err := aceoscore.MarshalCBOR(claims)
	if err != nil {
		panic(err)
	}
	ctiStore := aceoscore.NewMemoryCTIStore()
	ctiStore.SetClock(func() time.Time { return now })
	gw, err := aceoscore.NewGateway(aceoscore.GatewayConfig{
		Audience:   "rs-edge.example",
		Issuer:     "https://as.example",
		Clock:      func() time.Time { return now },
		CTIStore:   ctiStore,
		WindowSize: 32,
		Generator: aceoscore.DeterministicGenerator{
			N2:  bytes.Repeat([]byte{0x77}, 8),
			ID2: []byte{0x22},
		},
	})
	if err != nil {
		panic(err)
	}
	req := &aceoscore.AuthzInfoRequest{
		AccessToken:       token,
		Nonce1:            []byte{0x01, 0x8a, 0x27, 0x8f, 0x7f, 0xfa, 0xab, 0x55},
		ClientRecipientID: []byte{0x11},
	}
	respCBOR, ctx, err := gw.HandleAuthzInfoPayload(req.Encode())
	if err != nil {
		panic(err)
	}
	resp, err := aceoscore.DecodeAuthzInfoResponse(respCBOR)
	if err != nil {
		panic(err)
	}
	fmt.Printf("response N2 len=%d ID2=%x\n", len(resp.Nonce2), resp.ServerRecipientID)
	fmt.Printf("context scope=%s keyLen=%d ivLen=%d\n", ctx.Scope, len(ctx.SenderKey), len(ctx.CommonIV))

	kid := []byte{0x22} // client Sender ID == negotiated ID2 == RS Recipient ID
	piv0 := aceoscore.EncodePartialIV(0)
	if _, err := gw.GuardRequest(kid, piv0, "temperature_h"); err != nil {
		panic(err)
	}
	if _, err := gw.GuardRequest(kid, piv0, "temperature_h"); !errors.Is(err, aceoscore.ErrReplay) {
		panic(fmt.Sprintf("expected replay, got %v", err))
	}
	if _, err := gw.GuardRequest(kid, piv0, "admin"); !errors.Is(err, aceoscore.ErrScopeDenied) {
		panic(fmt.Sprintf("expected scope denied, got %v", err))
	}
	if err := gw.RevokeToken(cti); err != nil {
		panic(err)
	}
	fmt.Println("example OK; registry len =", gw.Registry().Len())
	// Output:
	// response N2 len=8 ID2=22
	// context scope=temperature_h keyLen=16 ivLen=13
	// example OK; registry len = 0
}
