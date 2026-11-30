package mqtt5sec

import (
	"errors"
	"strings"
	"testing"
)

// buildAuthenticatedGate drives the full CONNECT->AUTH(continue)->AUTH(success)
// exchange using the in-test SCRAM client and returns the gate plus the raw
// client packets so individual tests can replay/skip steps.
func buildExchange(t *testing.T) (*ConnectionAuth, *scramTestClient, [][]byte) {
	t.Helper()
	gate := NewConnectionAuth(newTestAuthenticator())
	client := newScramTestClient("deviceA", "correct horse", "client-nonce-gate")

	connectPkt := EncodeConnect("deviceA", SCRAMSHA256, []byte(client.clientFirst))
	connect, _, err := Decode(connectPkt)
	if err != nil {
		t.Fatalf("decode connect: %v", err)
	}
	resp1, err := gate.HandlePacket(connect)
	if err != nil {
		t.Fatalf("connect handling: %v", err)
	}
	if resp1.Reason != ReasonContinueAuth || gate.State() != ConnStateAuthContinue {
		t.Fatalf("after CONNECT reason=%#x state=%s", resp1.Reason, gate.State())
	}

	clientFinal, _, _, err := client.final(string(resp1.Data))
	if err != nil {
		t.Fatalf("client final: %v", err)
	}
	authPkt := EncodeAuth(ReasonContinueAuth, SCRAMSHA256, []byte(clientFinal))
	return gate, client, [][]byte{connectPkt, authPkt, authPkt}
}

func TestConnectionGateFullSuccess(t *testing.T) {
	gate, _, packets := buildExchange(t)
	auth, _, err := Decode(packets[1])
	if err != nil {
		t.Fatalf("decode auth: %v", err)
	}
	resp, err := gate.HandlePacket(auth)
	if err != nil {
		t.Fatalf("auth handling: %v", err)
	}
	if resp.Reason != ReasonSuccess || !gate.IsAuthenticated() {
		t.Fatalf("final reason=%#x authed=%v", resp.Reason, gate.IsAuthenticated())
	}
	if err := VerifyServerSignature(string(resp.Data),
		gate.Session().AuthMessage(), gate.Session().ServerKey()); err != nil {
		t.Fatalf("server signature: %v", err)
	}
}

// TestBusinessPacketBeforeAuthenticationRejected is the auth-skip guard: any
// PUBLISH/SUBSCRIBE (and other business traffic) before Authenticated must be
// rejected with ErrNotAuthenticated and force the gate to Failed/disconnect.
func TestBusinessPacketBeforeAuthenticationRejected(t *testing.T) {
	attacks := map[string][]byte{
		"publish-before-connect":   EncodePublish("a/b", 0, 0, []byte("x")),
		"subscribe-before-connect": EncodeSubscribe(1, "a/b", 0),
		"publish-after-connect":    EncodePublish("$SYS/broker/restart", 0, 0, nil),
		"subscribe-after-connect":  EncodeSubscribe(2, "$SYS/#", 0),
	}

	for name, wire := range attacks {
		t.Run(name, func(t *testing.T) {
			gate := NewConnectionAuth(newTestAuthenticator())
			pkt, _, err := Decode(wire)
			if err != nil {
				t.Fatalf("decode attack: %v", err)
			}

			// For "after-connect" cases, first advance to auth-continue.
			if strings.Contains(name, "after-connect") {
				client := newScramTestClient("deviceA", "correct horse", "n-"+name)
				connect, _, _ := Decode(EncodeConnect("deviceA", SCRAMSHA256,
					[]byte(client.clientFirst)))
				if _, err := gate.HandlePacket(connect); err != nil {
					t.Fatalf("setup connect: %v", err)
				}
			}

			_, err = gate.HandlePacket(pkt)
			if !errors.Is(err, ErrNotAuthenticated) {
				t.Fatalf("err = %v, want ErrNotAuthenticated", err)
			}
			if gate.State() != ConnStateFailed {
				t.Fatalf("state = %s, want failed (disconnect)", gate.State())
			}

			// Gate must stay closed after the violation.
			if _, err := gate.HandlePacket(pkt); !errors.Is(err, ErrGateClosed) {
				t.Fatalf("reuse err = %v, want ErrGateClosed", err)
			}
		})
	}
}

func TestConnectRequiresAuthMethod(t *testing.T) {
	gate := NewConnectionAuth(newTestAuthenticator())
	// CONNECT with no Authentication Method property.
	wire := EncodeConnect("deviceA", "", nil)
	pkt, _, err := Decode(wire)
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if _, err := gate.HandlePacket(pkt); !errors.Is(err, ErrAuthMethodRequired) {
		t.Fatalf("err = %v, want ErrAuthMethodRequired", err)
	}
}

func TestWrongAuthMethodRejected(t *testing.T) {
	gate := NewConnectionAuth(newTestAuthenticator())
	wire := EncodeConnect("deviceA", "PLAIN", []byte("creds"))
	pkt, _, err := Decode(wire)
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if _, err := gate.HandlePacket(pkt); !errors.Is(err, ErrAuthMethodMismatch) {
		t.Fatalf("err = %v, want ErrAuthMethodMismatch", err)
	}
}

func TestAuthSuccessReasonBeforeFinalRejected(t *testing.T) {
	gate := NewConnectionAuth(newTestAuthenticator())
	client := newScramTestClient("deviceA", "correct horse", "client-nonce-rsn")
	connect, _, _ := Decode(EncodeConnect("deviceA", SCRAMSHA256,
		[]byte(client.clientFirst)))
	if _, err := gate.HandlePacket(connect); err != nil {
		t.Fatalf("connect: %v", err)
	}
	// A client sending AUTH(Success) to skip the proof is invalid.
	badAuth, _, err := Decode(EncodeAuth(ReasonSuccess, SCRAMSHA256, nil))
	if err != nil {
		t.Fatalf("decode auth: %v", err)
	}
	if _, err := gate.HandlePacket(badAuth); !errors.Is(err, ErrAuthReason) {
		t.Fatalf("err = %v, want ErrAuthReason", err)
	}
}

func TestAuthenticatedStateRejectsReauthInput(t *testing.T) {
	gate, _, packets := buildExchange(t)
	auth, _, _ := Decode(packets[1])
	if _, err := gate.HandlePacket(auth); err != nil {
		t.Fatalf("complete auth: %v", err)
	}
	// After success the gate is closed; business traffic is handled by the
	// host's normal (post-auth) path, not the gate.
	pub, _, _ := Decode(EncodePublish("a/b", 0, 0, nil))
	if _, err := gate.HandlePacket(pub); !errors.Is(err, ErrGateClosed) {
		t.Fatalf("post-auth gate err = %v, want ErrGateClosed", err)
	}
}
