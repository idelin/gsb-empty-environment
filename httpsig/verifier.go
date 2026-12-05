package httpsig

import (
	"fmt"
	"net/http"
	"strings"
	"time"
)

// DefaultClockSkew is the tolerated clock difference for created/expires
// boundaries.
const DefaultClockSkew = 60 * time.Second

// DefaultMaxSignatureAge rejects signatures whose created timestamp is more
// than this far in the past even when no expires parameter is present.
const DefaultMaxSignatureAge = 5 * time.Minute

// DefaultReplayWindow is the replay-record lifetime used when a signature
// has no expires parameter.
const DefaultReplayWindow = 5 * time.Minute

// Policy declares which labels must verify and the security constraints the
// gateway enforces. Zero values are replaced by DefaultPolicy defaults in
// NewVerifier (see Config.Policy).
type Policy struct {
	// RequiredLabels are the Signature-Input/Signature labels that must be
	// present and fully verify. If empty, ["sig1"] is used.
	RequiredLabels []string
	// RequiredComponents is the minimum covered set every required label
	// must include (exact component identity, subset matching).
	RequiredComponents []ComponentRequirement
	// AllowedAlgorithms is the algorithm allowlist. Declared "alg" values
	// must be in this list and must equal the directory entry's Alg.
	// If empty, the six RFC 9421 registered algorithms are allowed.
	AllowedAlgorithms []Algorithm
	// ClockSkew bounds future-dated created and grace past expires.
	ClockSkew time.Duration
	// MaxAge bounds the age of a created timestamp; zero disables the age
	// check.
	MaxAge time.Duration
	// RequireCreated makes the "created" signature parameter mandatory.
	RequireCreated bool
	// RequireExpires makes the "expires" signature parameter mandatory.
	RequireExpires bool
	// ReplayWindow is the replay TTL for signatures without expires.
	ReplayWindow time.Duration
	// ReplayStore is the bounded anti-replay window. If nil a
	// MemoryReplayStore with DefaultMaxReplayEntries is used.
	ReplayStore ReplayStore
	// Now injects the clock (tests and deterministic gateways).
	Now func() time.Time
}

// DefaultPolicy returns a strict gateway policy: label sig1 required, all
// six RFC 9421 algorithms allowed (tighten AllowedAlgorithms to reject
// legacy/downgraded profiles), created/expires mandatory, 60s clock skew
// and a 5 minute age/replay window.
func DefaultPolicy() Policy {
	return Policy{
		RequiredLabels:    []string{"sig1"},
		AllowedAlgorithms: RegisteredAlgorithms(),
		ClockSkew:         DefaultClockSkew,
		MaxAge:            DefaultMaxSignatureAge,
		RequireCreated:    true,
		RequireExpires:    true,
		ReplayWindow:      DefaultReplayWindow,
		ReplayStore:       NewMemoryReplayStore(DefaultMaxReplayEntries),
	}
}

// Config wires the caller-provided key directory and verify callback with
// the enforcement policy.
type Config struct {
	// Lookup resolves keyid -> KeyEntry (caller key directory). Required.
	Lookup KeyLookup
	// Verify is the signature verification callback. If nil, StdlibVerify
	// (the stdlib-only RFC 9421 algorithm implementation) is used.
	Verify VerifyFunc
	// Policy is the enforcement policy; zero fields get DefaultPolicy
	// values.
	Policy Policy
}

// Verifier verifies RFC 9421 signatures and enforces coverage, algorithm
// binding, time windows and anti-replay. It is safe for concurrent use
// when the supplied Lookup, Verify and ReplayStore are.
type Verifier struct {
	lookup KeyLookup
	verify VerifyFunc
	policy Policy
	now    func() time.Time
}

// NewVerifier constructs a Verifier from Config, filling default policy
// values and the default stdlib verifier.
func NewVerifier(cfg Config) *Verifier {
	policy := cfg.Policy
	if len(policy.RequiredLabels) == 0 {
		policy.RequiredLabels = []string{"sig1"}
	}
	if len(policy.AllowedAlgorithms) == 0 {
		policy.AllowedAlgorithms = RegisteredAlgorithms()
	}
	if policy.ClockSkew <= 0 {
		policy.ClockSkew = DefaultClockSkew
	}
	if policy.MaxAge == 0 {
		policy.MaxAge = DefaultMaxSignatureAge
	}
	// MaxAge may be explicitly disabled with a negative value.
	if policy.MaxAge < 0 {
		policy.MaxAge = 0
	}
	if policy.ReplayWindow <= 0 {
		policy.ReplayWindow = DefaultReplayWindow
	}
	if policy.ReplayStore == nil {
		policy.ReplayStore = NewMemoryReplayStore(DefaultMaxReplayEntries)
	}
	now := policy.Now
	if now == nil {
		now = time.Now
	}
	verify := cfg.Verify
	if verify == nil {
		verify = func(alg Algorithm, entry KeyEntry, base, signature []byte) error {
			return StdlibVerify(alg, entry, base, signature)
		}
	}
	return &Verifier{lookup: cfg.Lookup, verify: verify, policy: policy, now: now}
}

// Result describes the labels successfully verified in one call.
type Result struct {
	// Labels are the verified policy labels in order.
	Labels []string
	// KeyIDs maps label -> resolved keyid.
	KeyIDs map[string]string
	// Algs maps label -> declared/bound algorithm.
	Algs map[string]string
	// Bases maps label -> reconstructed signature base (audit/debugging).
	Bases map[string][]byte
	// ReplayKeys are the anti-replay identities consumed for the call.
	ReplayKeys []string
}

type pendingReplay struct {
	id        string
	expiresAt time.Time
}

// VerifyHeader reads the Signature-Input and Signature field values from an
// http.Header (repeated field lines are joined with ", " as RFC 8941
// dictionary members) and verifies msg. Gateway hosts that parse raw header
// blocks into http.Header use this entry point.
func (v *Verifier) VerifyHeader(headers http.Header, msg *Message) (*Result, error) {
	if headers == nil {
		return nil, fmt.Errorf("httpsig: nil headers")
	}
	inputHeader := strings.Join(headers.Values("Signature-Input"), ", ")
	signatureHeader := strings.Join(headers.Values("Signature"), ", ")
	return v.Verify(inputHeader, signatureHeader, msg)
}

// VerifyRequest is the net/http convenience entry point. It adapts r and
// reads the Signature-Input and Signature headers from r.Header.
func (v *Verifier) VerifyRequest(r *http.Request) (*Result, error) {
	if r == nil {
		return nil, fmt.Errorf("httpsig: nil request")
	}
	msg := NewRequestMessage(r)
	return v.VerifyHeader(r.Header, msg)
}

// Verify parses the two raw header field values, selects the policy
// labels, and runs every invariant for each required label. All
// cryptographic checks complete before replay keys are committed, so a
// failed verification never consumes a replay slot.
func (v *Verifier) Verify(signatureInputHeader, signatureHeader string, msg *Message) (*Result, error) {
	if v.lookup == nil {
		return nil, fmt.Errorf("httpsig: no key lookup configured")
	}
	if msg == nil {
		return nil, fmt.Errorf("httpsig: nil message")
	}

	inputDict, err := ParseDictionary(signatureInputHeader)
	if err != nil {
		return nil, fmt.Errorf("%w: Signature-Input: %v", ErrMalformedHeader, err)
	}
	signatureDict, err := ParseDictionary(signatureHeader)
	if err != nil {
		return nil, fmt.Errorf("%w: Signature: %v", ErrMalformedHeader, err)
	}

	result := &Result{
		KeyIDs: make(map[string]string),
		Algs:   make(map[string]string),
		Bases:  make(map[string][]byte),
	}
	var pendings []pendingReplay

	for _, label := range v.policy.RequiredLabels {
		pending, err := v.verifyLabel(label, inputDict, signatureDict, msg, result)
		if err != nil {
			return result, err
		}
		pendings = append(pendings, *pending)
	}

	// Commit replay windows only after every required label has passed
	// structure, policy, time, binding and cryptographic checks. The
	// store's CheckAndAdd is atomic, so concurrent identical submissions
	// are serialized and exactly one wins.
	for _, pending := range pendings {
		if err := v.policy.ReplayStore.CheckAndAdd(pending.id, pending.expiresAt); err != nil {
			return result, fmt.Errorf("%w: %s", ErrReplay, pending.id)
		}
		result.ReplayKeys = append(result.ReplayKeys, pending.id)
	}
	return result, nil
}

func (v *Verifier) verifyLabel(
	label string,
	inputDict, signatureDict *SFDictionary,
	msg *Message,
	result *Result,
) (*pendingReplay, error) {
	inputMember, ok := inputDict.Get(label)
	if !ok || inputMember.Inner == nil {
		return nil, fmt.Errorf("%w: Signature-Input has no inner-list member %q", ErrLabelMissing, label)
	}
	signatureMember, ok := signatureDict.Get(label)
	if !ok || signatureMember.Item == nil {
		return nil, fmt.Errorf("%w: Signature has no byte-sequence member %q", ErrLabelMissing, label)
	}

	components := inputMember.Inner.Items
	signatureParams := inputMember.Inner.Params

	// Invariant 1: no duplicate component identity in the covered list.
	if err := checkNoDuplicates(label, components); err != nil {
		return nil, err
	}

	// Invariant 2: the policy minimum coverage set is satisfied.
	if err := CheckCoverage(label, components, v.policy.RequiredComponents); err != nil {
		return nil, err
	}

	// Invariant 3: mandatory signature parameters and algorithm allowlist.
	keyID, _ := ParamString(signatureParams, "keyid")
	if keyID == "" {
		return nil, fmt.Errorf("%w: label %q is missing string parameter keyid", ErrMalformedHeader, label)
	}
	algValue, _ := ParamString(signatureParams, "alg")
	if algValue == "" {
		return nil, fmt.Errorf("%w: label %q is missing string parameter alg", ErrMalformedHeader, label)
	}
	alg := Algorithm(algValue)
	if !algorithmAllowed(alg, v.policy.AllowedAlgorithms) {
		return nil, fmt.Errorf("%w: label %q declares %q", ErrAlgorithmDenied, label, alg)
	}

	created, hasCreated := ParamInt64(signatureParams, "created")
	expires, hasExpires := ParamInt64(signatureParams, "expires")
	nonce, _ := ParamString(signatureParams, "nonce")
	tag, _ := ParamString(signatureParams, "tag")

	// Invariant 4: created/expires time window with clock-skew tolerance.
	now := v.now()
	if v.policy.RequireCreated && !hasCreated {
		return nil, fmt.Errorf("%w: label %q requires created", ErrTimestamp, label)
	}
	if v.policy.RequireExpires && !hasExpires {
		return nil, fmt.Errorf("%w: label %q requires expires", ErrTimestamp, label)
	}
	if hasCreated {
		createdAt := time.Unix(created, 0)
		if createdAt.After(now.Add(v.policy.ClockSkew)) {
			return nil, fmt.Errorf("%w: label %q created=%d is ahead of current time by more than %s",
				ErrTimestamp, label, created, v.policy.ClockSkew)
		}
		if v.policy.MaxAge > 0 && now.Sub(createdAt) > v.policy.MaxAge {
			return nil, fmt.Errorf("%w: label %q created=%d is older than max age %s",
				ErrTimestamp, label, created, v.policy.MaxAge)
		}
	}
	if hasExpires {
		expiresAt := time.Unix(expires, 0)
		if hasCreated && expires <= created {
			return nil, fmt.Errorf("%w: label %q expires=%d must be after created=%d",
				ErrTimestamp, label, expires, created)
		}
		if now.After(expiresAt.Add(v.policy.ClockSkew)) {
			return nil, fmt.Errorf("%w: label %q expired at %d (skew %s)",
				ErrTimestamp, label, expires, v.policy.ClockSkew)
		}
	}

	// Invariant 5: key directory strict binding of keyid -> alg/key type.
	entry, err := v.lookup(keyID)
	if err != nil {
		return nil, fmt.Errorf("%w: label %q: %v", ErrUnknownKey, label, err)
	}
	if entry.Alg != alg {
		return nil, fmt.Errorf("%w: label %q keyid %q is bound to %q but header declares %q",
			ErrKeyBinding, label, keyID, entry.Alg, alg)
	}

	// Invariant 6: the Signature value must be an SF byte sequence.
	signature, ok := signatureMember.Item.Value.([]byte)
	if !ok {
		return nil, fmt.Errorf("%w: label %q Signature member is not a byte sequence", ErrMalformedHeader, label)
	}

	// Reconstruct the canonical signature base from the parsed headers and
	// the actual message, in covered-list order, with @signature-params.
	base, err := BuildBase(components, signatureParams, msg)
	if err != nil {
		return nil, err
	}

	// Invariant 7: caller verification callback over the exact base.
	if err := v.verify(alg, entry, base, signature); err != nil {
		return nil, fmt.Errorf("%w: label %q keyid %q: %v", ErrSignature, label, keyID, err)
	}

	// Invariant 8: derive the bounded replay identity. Commit happens in
	// Verify after all labels succeed.
	replayID := ReplayIdentity(keyID, nonce, tag, signature)
	expiresAt := now.Add(v.policy.ReplayWindow)
	if hasExpires {
		expiresAt = time.Unix(expires, 0).Add(v.policy.ClockSkew)
	}

	result.Labels = append(result.Labels, label)
	result.KeyIDs[label] = keyID
	result.Algs[label] = string(alg)
	result.Bases[label] = base
	return &pendingReplay{id: replayID, expiresAt: expiresAt}, nil
}
