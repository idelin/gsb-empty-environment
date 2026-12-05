package aceoscore

import (
	"sync"
	"time"
)

// ContextState is the lifecycle state of a negotiated OSCORE context.
type ContextState int

const (
	// ContextActive is usable for request authorization and replay checks.
	ContextActive ContextState = iota
	// ContextExpired means the bound CWT exp has elapsed.
	ContextExpired
	// ContextRevoked means the RS explicitly revoked the context/token.
	ContextRevoked
)

func (s ContextState) String() string {
	switch s {
	case ContextActive:
		return "active"
	case ContextExpired:
		return "expired"
	case ContextRevoked:
		return "revoked"
	default:
		return "unknown"
	}
}

// SecurityContext is the RS-side bidirectional OSCORE security context
// established from a validated CWT and the N1/N2 + ID1/ID2 exchange
// (RFC 9203 §4.3, RFC 8613 §3). It is strongly bound to the token scope
// and lifetime and owns the Partial IV replay window for client requests.
type SecurityContext struct {
	mu sync.RWMutex

	// Key is the RS-local unique context identifier (typically the CTI hex).
	Key string
	// CTI is the CWT ID that authorized this context.
	CTI []byte
	// MaterialID is the OSCORE_Input_Material `id` (stable client material id).
	MaterialID []byte
	// ClientSubject is the CWT sub claim.
	ClientSubject string
	// Issuer/Audience record the validated token binding.
	Issuer   string
	Audience string

	// Scope is the granted, space-delimited scope string from the token.
	Scope string
	// Scopes is the normalized scope token set.
	Scopes []string

	// Timing binding: the context dies with the token.
	IssuedAt  time.Time
	NotBefore time.Time
	ExpiresAt time.Time
	CreatedAt time.Time

	// Negotiation inputs and derived keying material.
	Material    *InputMaterial
	Nonce1      []byte
	Nonce2      []byte
	MasterSalt  []byte // salt || N1 || N2
	SenderID    []byte // ID1 (ace_client_recipientid): the RS Sender ID
	RecipientID []byte // ID2 (ace_server_recipientid): the RS Recipient ID
	IDContext   []byte

	HKDFAlg int64
	AEADAlg int64

	SenderKey    []byte // RS Sender Key (protects RS responses)
	RecipientKey []byte // RS Recipient Key (verifies client requests)
	CommonIV     []byte

	// Replay guards Partial IVs of incoming client requests.
	Replay *ReplayWindow

	state ContextState
}

// State returns the current lifecycle state, taking expiry into account.
func (c *SecurityContext) State(now time.Time) ContextState {
	c.mu.RLock()
	defer c.mu.RUnlock()
	if c.state == ContextRevoked {
		return ContextRevoked
	}
	if !c.ExpiresAt.IsZero() && !now.Before(c.ExpiresAt) {
		return ContextExpired
	}
	return ContextActive
}

// Active reports whether the context is currently usable at now.
func (c *SecurityContext) Active(now time.Time) bool {
	return c.State(now) == ContextActive
}

// Revoke immediately marks the context revoked.
func (c *SecurityContext) Revoke() {
	c.mu.Lock()
	c.state = ContextRevoked
	c.mu.Unlock()
}

// Authorize checks that requiredScope is covered by the token-bound scope and
// that the context is still active at now. It does not consume a Partial IV.
func (c *SecurityContext) Authorize(requiredScope string, now time.Time) error {
	c.mu.RLock()
	state := c.state
	expires := c.ExpiresAt
	scope := c.Scope
	key := c.Key
	c.mu.RUnlock()

	if state == ContextRevoked {
		return wrap(ErrContextRevoked, "context %s revoked", key)
	}
	if !expires.IsZero() && !now.Before(expires) {
		return wrap(ErrContextExpired, "context %s bound to token exp %s", key, expires.Format(time.RFC3339))
	}
	if requiredScope != "" && !ContainsScope(scope, requiredScope) {
		return wrap(ErrScopeDenied, "scope %q not in granted scope %q", requiredScope, scope)
	}
	return nil
}

// ObserveRequest authorizes a scoped request and consumes its Partial IV in
// the replay window. It is the single entry point for guarding incoming
// OSCORE-protected requests at the RS.
func (c *SecurityContext) ObserveRequest(requiredScope string, partialIV []byte, now time.Time) error {
	if err := c.Authorize(requiredScope, now); err != nil {
		return err
	}
	if c.Replay == nil {
		return wrap(ErrConfiguration, "context %s has no replay window", c.Key)
	}
	return c.Replay.AcceptPartialIV(partialIV)
}

// Snapshot returns a copy of the keying material for callers that perform the
// actual COSE/AEAD protect/unprotect with their injected crypto stack.
func (c *SecurityContext) Snapshot() ContextSnapshot {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return ContextSnapshot{
		Key:          c.Key,
		Scope:        c.Scope,
		ExpiresAt:    c.ExpiresAt,
		SenderID:     append([]byte(nil), c.SenderID...),
		RecipientID:  append([]byte(nil), c.RecipientID...),
		IDContext:    append([]byte(nil), c.IDContext...),
		MasterSalt:   append([]byte(nil), c.MasterSalt...),
		SenderKey:    append([]byte(nil), c.SenderKey...),
		RecipientKey: append([]byte(nil), c.RecipientKey...),
		CommonIV:     append([]byte(nil), c.CommonIV...),
		HKDFAlg:      c.HKDFAlg,
		AEADAlg:      c.AEADAlg,
	}
}

// ContextSnapshot is an immutable copy of the cryptographic parameters.
type ContextSnapshot struct {
	Key          string
	Scope        string
	ExpiresAt    time.Time
	SenderID     []byte
	RecipientID  []byte
	IDContext    []byte
	MasterSalt   []byte
	SenderKey    []byte
	RecipientKey []byte
	CommonIV     []byte
	HKDFAlg      int64
	AEADAlg      int64
}

// Registry stores active RS security contexts and enforces cross-context ID
// uniqueness. It is safe for concurrent use.
type Registry struct {
	mu sync.RWMutex
	// byKey maps the local context key (CTI hex) to the context.
	byKey map[string]*SecurityContext
	// byRecipientID maps ID2 (RS Recipient ID / client Sender ID) to context.
	byRecipientID map[string]*SecurityContext
	// bySenderID maps ID1 (RS Sender ID / client Recipient ID) to context.
	bySenderID map[string]*SecurityContext
	// byCTI maps raw CTI bytes to context key.
	byCTI map[string]string
}

// NewRegistry creates an empty context registry.
func NewRegistry() *Registry {
	return &Registry{
		byKey:         make(map[string]*SecurityContext),
		byRecipientID: make(map[string]*SecurityContext),
		bySenderID:    make(map[string]*SecurityContext),
		byCTI:         make(map[string]string),
	}
}

// Register inserts a context after enforcing:
//   - SenderID != RecipientID within the context (re-checked here);
//   - no other active context uses the same RecipientID (ID2 collision);
//   - no other active context uses the same SenderID (ID1 collision);
//   - no context with the same CTI exists.
//
// Expired/revoked contexts are purged from the indexes first so their IDs can
// be recycled.
func (r *Registry) Register(ctx *SecurityContext, now time.Time) error {
	if ctx == nil {
		return wrap(ErrConfiguration, "nil context")
	}
	if len(ctx.SenderID) == 0 || len(ctx.RecipientID) == 0 {
		return wrap(ErrRecipientIDConflict, "context %s has empty IDs", ctx.Key)
	}
	if bytesEqual(ctx.SenderID, ctx.RecipientID) {
		return wrap(ErrRecipientIDConflict, "context %s SenderID and RecipientID are identical", ctx.Key)
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	r.purgeLocked(now)

	if key, ok := r.byCTI[string(ctx.CTI)]; ok && key != ctx.Key {
		return wrap(ErrCTIReplay, "CTI already bound to context %s", key)
	}
	if existing, ok := r.byRecipientID[string(ctx.RecipientID)]; ok && existing.Key != ctx.Key {
		return wrap(ErrRecipientIDCollision, "Recipient ID ID2 %x already assigned to context %s", ctx.RecipientID, existing.Key)
	}
	if existing, ok := r.bySenderID[string(ctx.SenderID)]; ok && existing.Key != ctx.Key {
		return wrap(ErrRecipientIDCollision, "Sender ID ID1 %x already assigned to context %s", ctx.SenderID, existing.Key)
	}

	r.byKey[ctx.Key] = ctx
	r.byRecipientID[string(ctx.RecipientID)] = ctx
	r.bySenderID[string(ctx.SenderID)] = ctx
	if len(ctx.CTI) > 0 {
		r.byCTI[string(ctx.CTI)] = ctx.Key
	}
	return nil
}

// Get returns the context by local key.
func (r *Registry) Get(key string) (*SecurityContext, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	c, ok := r.byKey[key]
	return c, ok
}

// ByRecipientID returns the context selected by an incoming OSCORE request's
// kid, which carries the client Sender ID equal to ID2 (the RS Recipient ID).
func (r *Registry) ByRecipientID(id []byte) (*SecurityContext, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	c, ok := r.byRecipientID[string(id)]
	return c, ok
}

// BySenderID returns the context using the given RS Sender ID (ID1).
func (r *Registry) BySenderID(id []byte) (*SecurityContext, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	c, ok := r.bySenderID[string(id)]
	return c, ok
}

// ByCTI returns the context established from the given CWT ID.
func (r *Registry) ByCTI(cti []byte) (*SecurityContext, bool) {
	r.mu.RLock()
	key, ok := r.byCTI[string(cti)]
	r.mu.RUnlock()
	if !ok {
		return nil, false
	}
	return r.Get(key)
}

// Revoke marks the context identified by key revoked and removes it from the
// lookup indexes. It returns ErrContextNotFound if unknown.
func (r *Registry) Revoke(key string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	ctx, ok := r.byKey[key]
	if !ok {
		return wrap(ErrContextNotFound, "key=%s", key)
	}
	ctx.Revoke()
	r.removeLocked(ctx)
	return nil
}

// RevokeByCTI revokes the context bound to a CWT ID (token revocation path).
func (r *Registry) RevokeByCTI(cti []byte) error {
	r.mu.Lock()
	key, ok := r.byCTI[string(cti)]
	if !ok {
		r.mu.Unlock()
		return wrap(ErrContextNotFound, "cti=%x", cti)
	}
	ctx := r.byKey[key]
	ctx.Revoke()
	r.removeLocked(ctx)
	r.mu.Unlock()
	return nil
}

// SweepExpired revokes and removes all contexts whose token exp has passed.
// It returns the number of contexts removed.
func (r *Registry) SweepExpired(now time.Time) int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.purgeLocked(now)
}

// Len returns the number of registered contexts.
func (r *Registry) Len() int {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return len(r.byKey)
}

func (r *Registry) removeLocked(ctx *SecurityContext) {
	delete(r.byKey, ctx.Key)
	delete(r.byRecipientID, string(ctx.RecipientID))
	delete(r.bySenderID, string(ctx.SenderID))
	if len(ctx.CTI) > 0 {
		delete(r.byCTI, string(ctx.CTI))
	}
}

// purgeLocked removes contexts that are revoked or past expiry. It returns the
// number removed. Caller holds r.mu (write lock).
func (r *Registry) purgeLocked(now time.Time) int {
	removed := 0
	for key, ctx := range r.byKey {
		expired := !ctx.ExpiresAt.IsZero() && !now.Before(ctx.ExpiresAt)
		revoked := ctx.State(now) == ContextRevoked
		if expired || revoked {
			ctx.Revoke()
			delete(r.byKey, key)
			delete(r.byRecipientID, string(ctx.RecipientID))
			delete(r.bySenderID, string(ctx.SenderID))
			if len(ctx.CTI) > 0 {
				delete(r.byCTI, string(ctx.CTI))
			}
			removed++
		}
	}
	return removed
}

func bytesEqual(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
