package vexlink

import (
	"crypto/ed25519"
	"crypto/rand"
	"encoding/json"
	"fmt"
)

// Signed material content types.
const (
	TypeObjectSummary   = "vexlink/object-summary/v1"
	TypeArchiveManifest = "vexlink/archive-manifest/v1"
	TypeCandidateConfig = "vexlink/candidate-config/v1"
	TypeLinkManifest    = "vexlink/link-manifest/v1"
	TypeCertificate     = "vexlink/vex-certificate/v1"
)

// KeyPair is an ED25519 signing pair used by the offline signer helpers.
type KeyPair struct {
	ID      string
	Private ed25519.PrivateKey
	Public  ed25519.PublicKey
}

// GenerateKey creates a fresh ED25519 key pair with the given signer id.
func GenerateKey(id string) (*KeyPair, error) {
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		return nil, err
	}
	return &KeyPair{ID: id, Private: priv, Public: pub}, nil
}

// SignEnvelope canonicalises payload and detaches an ED25519 signature over
// those exact canonical bytes. No binary is ever involved.
func SignEnvelope(contentType, signerID string, payload any, priv ed25519.PrivateKey) (Envelope, error) {
	canonical, err := CanonicalJSON(payload)
	if err != nil {
		return Envelope{}, err
	}
	sig := ed25519.Sign(priv, canonical)
	return Envelope{
		ContentType: contentType,
		SignerID:    signerID,
		Payload:     Hex(append([]byte(nil), canonical...)),
		Signature:   Hex(sig),
	}, nil
}

// VerifyEnvelope checks the detached signature against the trusted key and
// decodes the canonical payload into out. A missing or untrusted signer is an
// explicit error so callers can degrade to an unknown verdict.
func VerifyEnvelope(env Envelope, trusted map[string]Hex, out any) error {
	key, ok := trusted[env.SignerID]
	if !ok {
		return fmt.Errorf("signer %q is not in the trusted key set", env.SignerID)
	}
	pub := ed25519.PublicKey(key)
	if len(pub) != ed25519.PublicKeySize {
		return fmt.Errorf("trusted key for %q has wrong length", env.SignerID)
	}
	if len(env.Signature) != ed25519.SignatureSize {
		return fmt.Errorf("envelope from %q has malformed signature", env.SignerID)
	}
	if !ed25519.Verify(pub, env.Payload, env.Signature) {
		return fmt.Errorf("signature from %q does not verify", env.SignerID)
	}
	if err := json.Unmarshal(env.Payload, out); err != nil {
		return fmt.Errorf("payload decode: %w", err)
	}
	return nil
}
