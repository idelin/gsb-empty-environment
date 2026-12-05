package aceoscore

import (
	"bytes"
	"errors"
	"testing"
	"time"
)

func TestRegistryGetRevokeByKeyAndSnapshot(t *testing.T) {
	gw := newTestGateway(t, nil)
	_, ctx := establishOK(t, gw, validRequest(buildCWT(t, defaultCWTSpec())))

	got, ok := gw.Registry().Get(ctx.Key)
	if !ok || got != ctx {
		t.Fatal("Registry.Get by key failed")
	}
	if !ctx.Active(testNow) {
		t.Fatal("fresh context must be active")
	}
	snap := ctx.Snapshot()
	if !bytes.Equal(snap.RecipientID, []byte{0x22}) ||
		len(snap.SenderKey) != 16 || len(snap.CommonIV) != 13 ||
		snap.AEADAlg != AlgAESCCM1664128 || snap.HKDFAlg != AlgHKDFSHA256 {
		t.Fatalf("snapshot content wrong: %+v", snap)
	}
	// Snapshot slices are copies: mutating them must not touch the context.
	snap.SenderKey[0] ^= 0xff
	if ctx.SenderKey[0] == snap.SenderKey[0] {
		t.Fatal("Snapshot must return independent copies")
	}

	if err := gw.Registry().Revoke(ctx.Key); err != nil {
		t.Fatalf("Revoke by key: %v", err)
	}
	if _, ok := gw.Registry().Get(ctx.Key); ok {
		t.Fatal("revoked context must be removed")
	}
	if ctx.State(testNow) != ContextRevoked {
		t.Fatal("context state must be revoked")
	}
	if err := gw.Registry().Revoke(ctx.Key); !errors.Is(err, ErrContextNotFound) {
		t.Fatalf("double revoke: %v", err)
	}
}

func TestReplayWindowSizeClampingAndDefaults(t *testing.T) {
	w := NewReplayWindow(0)
	if w.Size() != DefaultReplayWindowSize {
		t.Fatalf("zero size clamped to %d", w.Size())
	}
	w2 := NewReplayWindow(MaxReplayWindowSize + 10)
	if w2.Size() != MaxReplayWindowSize {
		t.Fatalf("oversized window clamped to %d", w2.Size())
	}
}

func TestCryptoGeneratorWithInjectableEntropy(t *testing.T) {
	entropy := bytes.NewReader(bytes.Repeat([]byte{0x5a}, 128))
	gen := &CryptoNegotiationGenerator{Rand: entropy, NonceLength: 12, RecipientIDLen: 4}
	n1, err := gen.GenerateNonce()
	if err != nil || len(n1) != 12 || n1[0] != 0x5a {
		t.Fatalf("GenerateNonce = %x err=%v", n1, err)
	}
	id, err := gen.GenerateServerRecipientID()
	if err != nil || len(id) != 4 {
		t.Fatalf("GenerateServerRecipientID = %x err=%v", id, err)
	}
	// Defaults satisfy the nonce floor.
	def := NewCryptoNegotiationGenerator()
	n2, err := def.GenerateNonce()
	if err != nil || len(n2) < MinNonceLength {
		t.Fatalf("default nonce = %d bytes err=%v", len(n2), err)
	}
	id2, err := def.GenerateServerRecipientID()
	if err != nil || len(id2) != 7 {
		t.Fatalf("default ID2 len = %d err=%v", len(id2), err)
	}
}

func TestDeterministicGeneratorCopies(t *testing.T) {
	g := DeterministicGenerator{N2: []byte{1, 2, 3, 4, 5, 6, 7, 8}, ID2: []byte{9}}
	n, _ := g.GenerateNonce()
	n[0] = 0xff
	n2, _ := g.GenerateNonce()
	if n2[0] != 1 {
		t.Fatal("generator must return fresh copies")
	}
}

func TestContextStateString(t *testing.T) {
	c := &SecurityContext{state: ContextRevoked}
	if c.State(testNow) != ContextRevoked || ContextRevoked.String() != "revoked" {
		t.Fatal("revoked state/string wrong")
	}
	c2 := &SecurityContext{ExpiresAt: testNow.Add(-time.Second)}
	if c2.State(testNow) != ContextExpired || ContextExpired.String() != "expired" {
		t.Fatal("expired state/string wrong")
	}
}

func TestMemoryCTIStoreLenAndRevoke(t *testing.T) {
	s := NewMemoryCTIStore()
	s.SetClock(testClock())
	if s.Len() != 0 {
		t.Fatal("new store must be empty")
	}
	if err := s.Consume([]byte("a"), testNow.Add(time.Hour)); err != nil {
		t.Fatal(err)
	}
	if s.Len() != 1 {
		t.Fatalf("len = %d", s.Len())
	}
	s.Revoke([]byte("b"))
	if s.Len() != 2 {
		t.Fatalf("revoke inserts marker, len = %d", s.Len())
	}
}
