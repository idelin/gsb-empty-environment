package stirshaken_test

import (
	"errors"
	"testing"
	"time"

	ss "formal.local/w06-72f8f163b9"
)

func TestReplayCacheDedupAndExpiry(t *testing.T) {
	now := fixedNow()
	cache := ss.NewReplayCache(60 * time.Second)
	key := ss.ReplayKey{OrigID: testUUID, OrigTN: testOrigTN, Iat: now.Unix()}

	if err := cache.CheckAndAdd(key, now); err != nil {
		t.Fatalf("first add: %v", err)
	}
	if err := cache.CheckAndAdd(key, now.Add(10*time.Second)); !errors.Is(err, ss.ErrReplay) {
		t.Fatalf("expected ErrReplay within TTL, got %v", err)
	}
	if !cache.Has(key, now.Add(30*time.Second)) {
		t.Fatal("key should be live at +30s")
	}
	// After TTL the entry is evicted and the tuple is accepted again.
	if err := cache.CheckAndAdd(key, now.Add(61*time.Second)); err != nil {
		t.Fatalf("re-add after expiry should succeed: %v", err)
	}
	if removed := cache.Purge(now.Add(122 * time.Second)); removed < 1 {
		t.Fatalf("Purge should remove expired entries, removed=%d", removed)
	}

	// Distinct origid tuples do not collide.
	key2 := key
	key2.OrigID = testUUID2
	if err := cache.CheckAndAdd(key2, now); err != nil {
		t.Fatalf("distinct origid should be allowed: %v", err)
	}
}

func TestAttestationPolicyMatching(t *testing.T) {
	p, err := ss.NewAttestationPolicy("+86-138-0013-8")
	if err != nil {
		t.Fatalf("policy: %v", err)
	}
	if !p.RequiresFullAttestation(testOrigTN) {
		t.Fatal("prefix should match testOrigTN after normalization")
	}
	if p.RequiresFullAttestation(testDestTN) {
		t.Fatal("dest segment must not match the orig prefix")
	}
	if err := p.Check(testOrigTN, ss.AttestFull); err != nil {
		t.Fatalf("A should pass: %v", err)
	}
	if err := p.Check(testOrigTN, ss.AttestPartial); !errors.Is(err, ss.ErrAttestDowngrade) {
		t.Fatalf("B should downgrade, got %v", err)
	}
	if err := p.Check(testOrigTN, ss.AttestGateway); !errors.Is(err, ss.ErrAttestDowngrade) {
		t.Fatalf("C should downgrade, got %v", err)
	}
	if err := p.Check(testOrigTN, ""); !errors.Is(err, ss.ErrAttestDowngrade) {
		t.Fatalf("missing attest should downgrade, got %v", err)
	}
	if err := p.Check(testDestTN, ss.AttestGateway); err != nil {
		t.Fatalf("non-registered segment should not be policed: %v", err)
	}
	if _, err := ss.NewAttestationPolicy("not-a-prefix!!"); err == nil {
		t.Fatal("invalid prefix should error")
	}
}
