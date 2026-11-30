package mqtt5sec

import (
	"errors"
	"testing"
)

// TestEndToEndAuthenticatedAuthorizedFlow wires the decoder, the enhanced
// authentication gate and the topic ACL together, proving a constrained
// device cannot bypass auth or escalate to $SYS control topics.
func TestEndToEndAuthenticatedAuthorizedFlow(t *testing.T) {
	gate := NewConnectionAuth(newTestAuthenticator())
	client := newScramTestClient("deviceA", "correct horse", "e2e-nonce")

	// 1. CONNECT with AuthenticationMethod starts the challenge.
	connect, _, err := Decode(EncodeConnect("deviceA", SCRAMSHA256,
		[]byte(client.clientFirst)))
	if err != nil {
		t.Fatalf("decode CONNECT: %v", err)
	}
	challenge, err := gate.HandlePacket(connect)
	if err != nil || challenge.Reason != ReasonContinueAuth {
		t.Fatalf("challenge step: resp=%v err=%v", challenge, err)
	}

	// 2. Any business packet interleaved during the challenge is disconnected.
	earlyPub, _, _ := Decode(EncodePublish("telemetry/up", 0, 0, []byte("leak")))
	if _, err := gate.HandlePacket(earlyPub); !errors.Is(err, ErrNotAuthenticated) {
		t.Fatalf("interleaved PUBLISH err = %v", err)
	}

	// The gate is now failed and cannot be rescued by later AUTH.
	clientFinal, _, _, _ := client.final(string(challenge.Data))
	lateAuth, _, _ := Decode(EncodeAuth(ReasonContinueAuth, SCRAMSHA256,
		[]byte(clientFinal)))
	if _, err := gate.HandlePacket(lateAuth); !errors.Is(err, ErrGateClosed) {
		t.Fatalf("rescue after violation err = %v, want ErrGateClosed", err)
	}

	// 3. A fresh connection completes the exchange correctly.
	client2 := newScramTestClient("deviceA", "correct horse", "e2e-nonce")
	gate2 := NewConnectionAuth(newTestAuthenticator())
	ch3, err := gate2.HandlePacket(connect)
	if err != nil {
		t.Fatalf("second connect: %v", err)
	}
	final2, _, _, err := client2.final(string(ch3.Data))
	if err != nil {
		t.Fatalf("client2 final: %v", err)
	}
	auth2, _, err := Decode(EncodeAuth(ReasonContinueAuth, SCRAMSHA256,
		[]byte(final2)))
	if err != nil {
		t.Fatalf("decode auth2: %v", err)
	}
	resp, err := gate2.HandlePacket(auth2)
	if err != nil || !gate2.IsAuthenticated() {
		t.Fatalf("final auth: resp=%v err=%v authed=%v",
			resp, err, gate2.IsAuthenticated())
	}

	// 4. Post-auth, the ACL enforces least-privilege topic isolation.
	acl, err := NewACL([]string{
		"telemetry/up",
		"telemetry/+/event",
		"$share/fleet/telemetry/up",
	})
	if err != nil {
		t.Fatalf("NewACL: %v", err)
	}

	allowedSubs := []string{
		"telemetry/up",
		"telemetry/temp/event",
		"$share/fleet/telemetry/up",
	}
	for _, sub := range allowedSubs {
		if err := acl.AuthorizeSubscribe(sub); err != nil {
			t.Errorf("allowed subscription %q denied: %v", sub, err)
		}
	}

	deniedSubs := []string{
		"#",
		"$SYS/#",
		"$SYS/broker/control/restart",
		"telemetry/up/secret",
		"$share/fleet/$SYS/broker",
	}
	for _, sub := range deniedSubs {
		if err := acl.AuthorizeSubscribe(sub); !errors.Is(err, ErrFilterNotCovered) {
			t.Errorf("subscription %q err = %v, want ErrFilterNotCovered", sub, err)
		}
	}

	if err := acl.AuthorizePublish("telemetry/up"); err != nil {
		t.Errorf("allowed publish denied: %v", err)
	}
	if err := acl.AuthorizePublish("$SYS/broker/control/restart"); !errors.Is(err, ErrAccessDenied) {
		t.Errorf("system publish err = %v, want ErrAccessDenied", err)
	}
}

// TestVarIntToAuthPipeline demonstrates malformed framing is rejected before
// any state-machine logic can run.
func TestVarIntToAuthPipeline(t *testing.T) {
	// Non-canonical remaining length on an otherwise AUTH-shaped packet.
	wire := []byte{0xf0, 0x80, 0x00}
	if _, _, err := Decode(wire); !errors.Is(err, ErrVarIntNonCanonical) {
		t.Fatalf("pipeline VBI err = %v", err)
	}
}
