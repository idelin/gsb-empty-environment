package stepup

import (
	"context"
	"encoding/json"
	"net/http"
	"time"
)

type claimsContextKey struct{}

// WithClaims attaches already-verified claims to a request context. The
// upstream signature-verifying authentication middleware must call this before
// the step-up middleware runs.
func WithClaims(ctx context.Context, claims Claims) context.Context {
	return context.WithValue(ctx, claimsContextKey{}, claims)
}

// ClaimsFromContext returns the verified claims attached by WithClaims.
func ClaimsFromContext(ctx context.Context) (Claims, bool) {
	claims, ok := ctx.Value(claimsContextKey{}).(Claims)
	return claims, ok
}

// ClaimsExtractor extracts the verified authentication context from a
// request. Implementations typically read claims from the request context
// populated by an upstream JWT/introspection authenticator.
type ClaimsExtractor func(*http.Request) (Claims, error)

// ContextClaimsExtractor is the default extractor: it reads claims placed by
// WithClaims.
func ContextClaimsExtractor(request *http.Request) (Claims, error) {
	claims, ok := ClaimsFromContext(request.Context())
	if !ok {
		return Claims{}, ErrIdentityMissing
	}
	return claims, nil
}

// ChallengeSink observes every challenge issued by the middleware (audit log,
// metrics, alerting).
type ChallengeSink func(challenge Challenge, decision Decision)

// Middleware enforces a Policy on an HTTP handler chain. A request whose
// verified claims do not meet the policy is stopped with 401 and the RFC 9470
// WWW-Authenticate challenge; the wrapped business handler is never invoked.
type Middleware struct {
	// Policy is the per-interface step-up policy.
	Policy Policy
	// Extract obtains verified claims from the request. Defaults to
	// ContextClaimsExtractor.
	Extract ClaimsExtractor
	// Now is the evaluation clock; defaults to time.Now.
	Now func() time.Time
	// Store optionally persists challenges so the post-step-up verifier can
	// bind the new credential to the same baseline and session.
	Store *ChallengeStore
	// Sink optionally receives each issued challenge.
	Sink ChallengeSink
	// WriteBody controls whether a small JSON denial body is written alongside
	// the challenge header. Defaults to true in NewMiddleware.
	WriteBody bool
	// TicketHeader is the optional response header carrying the store ticket
	// id when Store is configured. An empty string disables it. Defaults to
	// "X-Step-Up-Challenge-Id" in NewMiddleware.
	TicketHeader string
}

// NewMiddleware constructs a Middleware with sensible defaults.
func NewMiddleware(policy Policy, extract ClaimsExtractor) *Middleware {
	if extract == nil {
		extract = ContextClaimsExtractor
	}
	return &Middleware{
		Policy:       policy,
		Extract:      extract,
		Now:          time.Now,
		WriteBody:    true,
		TicketHeader: "X-Step-Up-Challenge-Id",
	}
}

// Wrap returns an http.Handler that enforces the policy before invoking next.
// It implements the conventional func(http.Handler) http.Handler middleware
// shape.
func (m *Middleware) Wrap(next http.Handler) http.Handler {
	if next == nil {
		next = http.NotFoundHandler()
	}
	m.prepare()
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		m.enforce(w, r, next)
	})
}

// Handler is an alias of Wrap.
func (m *Middleware) Handler(next http.Handler) http.Handler {
	return m.Wrap(next)
}

func (m *Middleware) prepare() {
	if m.Extract == nil {
		m.Extract = ContextClaimsExtractor
	}
	if m.Now == nil {
		m.Now = time.Now
	}
	if m.TicketHeader != "" || m.Store != nil {
		if m.TicketHeader == "" {
			m.TicketHeader = "X-Step-Up-Challenge-Id"
		}
	}
}

func (m *Middleware) enforce(w http.ResponseWriter, r *http.Request, next http.Handler) {
	if err := m.Policy.Validate(); err != nil {
		http.Error(w, "stepup: invalid policy configuration", http.StatusInternalServerError)
		return
	}
	now := m.Now()

	claims, err := m.Extract(r)
	if err != nil {
		challenge := NewChallenge(m.Policy, []FailureReason{ReasonIdentityMissing}, now)
		decision := Decision{
			Allowed: false,
			Reasons: challenge.Reasons,
			Policy:  m.Policy,
			Now:     now,
		}
		m.writeDenial(w, challenge, decision)
		return
	}

	decision := Evaluate(m.Policy, claims, now)
	if decision.Allowed {
		next.ServeHTTP(w, r)
		return
	}
	m.writeDenial(w, decision.Challenge(), decision)
}

// denialBody is the optional JSON representation of the refusal. The
// authoritative RFC 9470 signal is the WWW-Authenticate header.
type denialBody struct {
	Error         string   `json:"error"`
	Reasons       []string `json:"reasons,omitempty"`
	ACRValues     []string `json:"acr_values,omitempty"`
	MaxAgeSeconds int64    `json:"max_age,omitempty"`
}

func (m *Middleware) writeDenial(w http.ResponseWriter, challenge Challenge, decision Decision) {
	if m.Store != nil {
		if id, err := m.Store.Save(challenge, decision.Claims.Subject); err == nil && id != "" {
			challenge.ID = id
			if m.TicketHeader != "" {
				w.Header().Set(m.TicketHeader, id)
			}
		}
	}
	if m.Sink != nil {
		m.Sink(challenge, decision)
	}

	w.Header().Set(headerWWWAuthenticate, challenge.HeaderValue())
	if m.WriteBody {
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		w.WriteHeader(http.StatusUnauthorized)
		_ = json.NewEncoder(w).Encode(denialBody{
			Error:         ErrorInsufficientUserAuthentication,
			Reasons:       reasonStrings(challenge.Reasons),
			ACRValues:     challenge.ACRValues,
			MaxAgeSeconds: int64(challenge.MaxAge / time.Second),
		})
		return
	}
	w.WriteHeader(http.StatusUnauthorized)
}

func reasonStrings(reasons []FailureReason) []string {
	if len(reasons) == 0 {
		return nil
	}
	out := make([]string, 0, len(reasons))
	for _, reason := range reasons {
		out = append(out, string(reason))
	}
	return out
}

// ContextMiddleware is a convenience constructor for the common wiring where
// verified claims are placed in the request context by an upstream
// authenticator.
func ContextMiddleware(policy Policy, next http.Handler) http.Handler {
	return NewMiddleware(policy, ContextClaimsExtractor).Wrap(next)
}
