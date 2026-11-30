package memmount

import (
	"errors"
	"testing"
)

func TestManifestChainSignAndVerify(t *testing.T) {
	signer := NewHMACSigner([]byte("host-in-memory-key"))

	root := Manifest{
		Level:      0,
		PathPrefix: "",
		Bindings: []Attested{
			{Path: "a", Node: regNode("objA", 0, 128, MaskRead)},
		},
	}
	if err := root.Sign(signer); err != nil {
		t.Fatal(err)
	}
	child := Manifest{
		Level:        1,
		PathPrefix:   "a",
		ParentDigest: root.Digest,
		Bindings: []Attested{
			{Path: "a/secret", Node: regNode("objA", 0, 128, MaskRead)},
		},
	}
	if err := child.Sign(signer); err != nil {
		t.Fatal(err)
	}

	if err := VerifyChain(signer, []Manifest{root, child}); err != nil {
		t.Fatalf("valid chain rejected: %v", err)
	}

	// Tamper with a binding after signing: digest self-check must fire.
	tampered := child
	tampered.Bindings[0].Node.Mask = MaskRead | MaskWrite
	if err := tampered.Verify(signer, &root); !errors.Is(err, ErrDigest) {
		t.Fatalf("expected digest error, got %v", err)
	}

	// Break the parent linkage.
	orphan := child
	orphan.ParentDigest = Digest{}
	orphan.Digest = orphan.ComputeDigest()
	sig, _ := signer.Sign(orphan.Digest[:])
	orphan.Signature = sig
	if err := orphan.Verify(signer, &root); !errors.Is(err, ErrParentDigest) {
		t.Fatalf("expected parent digest error, got %v", err)
	}

	// A foreign key must fail signature verification. Use a fresh,
	// structurally intact copy so the digest check passes first.
	foreign := NewHMACSigner([]byte("attacker-key"))
	foreignSigned := child
	foreignSigned.Digest = foreignSigned.ComputeDigest()
	foreignSig, _ := foreign.Sign(foreignSigned.Digest[:])
	foreignSigned.Signature = foreignSig
	if err := foreignSigned.Verify(signer, &root); !errors.Is(err, ErrSignature) {
		t.Fatalf("expected signature error, got %v", err)
	}
}

func TestSignedCheckpointRoundTrip(t *testing.T) {
	signer := NewHMACSigner([]byte("host-in-memory-key"))
	cp := Checkpoint{Entries: []Attested{
		{Path: "a/secret", Node: regNode("objA", 0, 128, MaskRead)},
		{Path: "a/ghost", Missing: true},
	}}
	signed, err := SignCheckpoint(signer, cp)
	if err != nil {
		t.Fatal(err)
	}
	if err := signed.Verify(signer); err != nil {
		t.Fatalf("valid checkpoint rejected: %v", err)
	}

	signed.Checkpoint.Entries[0].Node.Object = "objEvil"
	if err := signed.Verify(signer); !errors.Is(err, ErrDigest) {
		t.Fatalf("expected digest error after tamper, got %v", err)
	}
}
