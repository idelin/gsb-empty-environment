package usm

import (
	"bytes"
	"testing"
)

func TestAddPasswordUserUsesEngineIDLocalizedKey(t *testing.T) {
	clock := NewManualClock(7)
	engineID := []byte("specific-engine-id")
	agent := NewAgent(engineID, 2, clock)
	user := agent.AddPasswordUser("ops", "maplesyrup", LevelAuthPriv, nil)

	wantKey := DeriveLocalizedKeySHA256("maplesyrup", engineID)
	if !bytes.Equal(user.AuthKey, wantKey) {
		t.Fatal("AddPasswordUser did not derive the EngineID-localized HMAC-SHA-256 key")
	}
	if !bytes.Equal(user.PrivKey, wantKey) {
		t.Fatal("default privacy key should use the same localized key material")
	}
	if user.Privacy == nil {
		t.Fatal("authPriv user should receive a default AES privacy protocol")
	}
	if got := agent.User("ops"); got != user {
		t.Fatal("agent did not install the returned user")
	}
	if got := agent.EngineID(); !bytes.Equal(got, engineID) {
		t.Fatalf("EngineID accessor = %x", got)
	}
	if got := agent.CurrentTiming(); got != (Timing{Boots: 2, Time: 7}) {
		t.Fatalf("CurrentTiming = %+v", got)
	}
}

func TestComputeAuthDigestMatchesHMACHelper(t *testing.T) {
	key := []byte("key")
	message := []byte("zero-filled whole message")
	if got := ComputeAuthDigest(key, message); !bytes.Equal(got, HMACSHA256(key, message)) {
		t.Fatal("ComputeAuthDigest does not delegate to HMAC-SHA-256")
	}
}
