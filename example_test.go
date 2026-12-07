package skverify_test

import (
	"crypto/ed25519"
	"fmt"

	skverify "formal.local/w08-9acfa98e84"
)

// ExamplePolicy_VerifyBlobs shows the full bastion verification flow for an
// sk-ssh-ed25519@openssh.com key: encode the public key and signature
// frame exactly as PROTOCOL.u2f requires, enforce the application
// whitelist plus UP/UV flags, and track the per-key counter.
func ExamplePolicy_VerifyBlobs() {
	application := "ssh:bastion.example.com"
	message := []byte("SSH userauth challenge bytes")
	flags := skverify.FlagUP | skverify.FlagUV
	counter := uint32(1)

	// In production this key material comes from the parsed authorized_keys
	// blob / SSH public key; a fixed seed keeps the example deterministic.
	seed := []byte("0123456789abcdef0123456789abcdef")
	privateKey := ed25519.NewKeyFromSeed(seed)
	publicKey := privateKey.Public().(ed25519.PublicKey)

	challenge := skverify.SignedChallengeData(application, flags, counter, message)
	innerSignature := ed25519.Sign(privateKey, challenge)

	publicKeyBlob, err := (&skverify.PublicKey{
		Type:        skverify.TypeSKEd25519,
		Application: application,
		Ed25519:     publicKey,
	}).MarshalSSH()
	if err != nil {
		panic(err)
	}
	signatureFrameBlob, err := (&skverify.SignatureFrame{
		Type:           skverify.TypeSKEd25519,
		InnerSignature: innerSignature,
		Flags:          flags,
		Counter:        counter,
	}).MarshalSSH()
	if err != nil {
		panic(err)
	}

	// Use skverify.NewFileCounterStore("/var/lib/sk-counters.json") for
	// durable counter tracking across service restarts.
	policy := skverify.NewPolicy(
		[]string{application},
		skverify.NewMemoryCounterStore(),
	).WithRequireUV()

	result, err := policy.VerifyBlobs(publicKeyBlob, signatureFrameBlob, message)
	if err != nil {
		panic(err)
	}
	fmt.Printf("verified app=%s counter=%d flags=%d\n", result.Application, result.Counter, result.Flags)

	// Output:
	// verified app=ssh:bastion.example.com counter=1 flags=5
}
