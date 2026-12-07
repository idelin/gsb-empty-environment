package skverify

import (
	"fmt"
	"sync"
)

// VerificationResult is the outcome of a successful Policy.Verify call.
type VerificationResult struct {
	// KeyID is the stable per-key counter-store identifier.
	KeyID string
	// Fingerprint is the OpenSSH-style SHA256 fingerprint of the key.
	Fingerprint string
	// Application is the whitelisted application string from the key.
	Application string
	// Flags is the authenticator flags byte from the frame.
	Flags byte
	// Counter is the accepted signature counter.
	Counter uint32
	// PublicKey is the parsed public key.
	PublicKey *PublicKey
	// Frame is the parsed signature frame.
	Frame *SignatureFrame
}

// Policy is the server-side verification policy for SK user
// authentication.
//
// The zero value is usable with an empty application whitelist (every
// application is rejected) and an in-memory counter store; prefer
// NewPolicy for explicit configuration. Policy is safe for concurrent use
// when the configured CounterStore is.
type Policy struct {
	// AllowedApplications is the exact-match server whitelist of
	// application strings (for example "ssh:bastion.example.com").
	AllowedApplications []string
	// RequireUV, when true, requires the UV (0x04) flag in addition to the
	// always-mandatory UP (0x01) flag.
	RequireUV bool
	// Counters persists per-key counters. When nil, a shared in-memory
	// store is used.
	Counters CounterStore

	memoryOnce sync.Once
	memory     CounterStore
}

// NewPolicy builds a Policy with the given application whitelist and
// counter store. A nil store selects a fresh in-memory store.
func NewPolicy(allowedApplications []string, counters CounterStore) *Policy {
	if counters == nil {
		counters = NewMemoryCounterStore()
	}
	return &Policy{
		AllowedApplications: append([]string(nil), allowedApplications...),
		RequireUV:           false,
		Counters:            counters,
	}
}

// WithRequireUV returns the policy with UV enforcement enabled. It returns
// the same receiver for convenient chaining.
func (p *Policy) WithRequireUV() *Policy {
	p.RequireUV = true
	return p
}

func (p *Policy) applicationAllowed(application string) bool {
	for _, allowed := range p.AllowedApplications {
		if allowed == application {
			return true
		}
	}
	return false
}

func (p *Policy) counterStore() CounterStore {
	if p.Counters != nil {
		return p.Counters
	}
	p.memoryOnce.Do(func() { p.memory = NewMemoryCounterStore() })
	return p.memory
}

// CheckFlags enforces the authenticator flag policy: UP (0x01) is always
// required; UV (0x04) is required when requireUV is true.
func CheckFlags(flags byte, requireUV bool) error {
	if flags&FlagUP == 0 {
		return fmt.Errorf("%w: flags=0x%02x", ErrUPRequired, flags)
	}
	if requireUV && flags&FlagUV == 0 {
		return fmt.Errorf("%w: flags=0x%02x (UP set, UV clear)", ErrUVRequired, flags)
	}
	return nil
}

// VerifyBlobs parses the raw public key blob and signature frame and runs
// the full policy and verification flow against message (the SSH
// authentication challenge bytes covered by the signature).
func (p *Policy) VerifyBlobs(publicKeyBlob, signatureFrameBlob, message []byte) (*VerificationResult, error) {
	publicKey, err := ParsePublicKey(publicKeyBlob)
	if err != nil {
		return nil, err
	}
	frame, err := ParseSignatureFrame(signatureFrameBlob)
	if err != nil {
		return nil, err
	}
	return p.Verify(publicKey, frame, message)
}

// Verify runs the complete verification flow for already-parsed objects:
//
//  1. application must exactly match the whitelist;
//  2. UP flag must be set, and UV when RequireUV is enabled;
//  3. the reconstructed U2F challenge data must verify against the key;
//  4. the key's persisted counter must be strictly smaller than frame.Counter;
//  5. the new counter is persisted before returning success.
//
// Counter and persistence checks run only after the signature is proven
// valid, so forged frames can never advance stored state.
func (p *Policy) Verify(key *PublicKey, frame *SignatureFrame, message []byte) (*VerificationResult, error) {
	if p == nil {
		return nil, fmt.Errorf("%w: nil policy", ErrInvalidArgument)
	}
	if key == nil {
		return nil, fmt.Errorf("%w: nil public key", ErrInvalidArgument)
	}
	if frame == nil {
		return nil, fmt.Errorf("%w: nil signature frame", ErrInvalidArgument)
	}

	if !p.applicationAllowed(key.Application) {
		return nil, fmt.Errorf("%w: application %q", ErrApplicationNotAllowed, key.Application)
	}
	if err := CheckFlags(frame.Flags, p.RequireUV); err != nil {
		return nil, err
	}
	if err := VerifySignature(key, frame, message); err != nil {
		return nil, err
	}

	keyID, err := key.KeyID()
	if err != nil {
		return nil, err
	}
	fingerprint, err := key.FingerprintSHA256()
	if err != nil {
		return nil, err
	}

	store := p.counterStore()
	lastCounter, found, err := store.Get(keyID)
	if err != nil {
		return nil, fmt.Errorf("%w: load key %s: %v", ErrCounterStore, keyID, err)
	}
	if found && frame.Counter <= lastCounter {
		return nil, fmt.Errorf("%w: key %s (fp %s) presented counter %d but stored counter is %d",
			ErrCounterReplay, keyID, fingerprint, frame.Counter, lastCounter)
	}
	if err := store.Set(keyID, frame.Counter); err != nil {
		return nil, fmt.Errorf("%w: persist key %s counter %d: %v",
			ErrCounterStore, keyID, frame.Counter, err)
	}

	return &VerificationResult{
		KeyID:       keyID,
		Fingerprint: fingerprint,
		Application: key.Application,
		Flags:       frame.Flags,
		Counter:     frame.Counter,
		PublicKey:   key,
		Frame:       frame,
	}, nil
}
