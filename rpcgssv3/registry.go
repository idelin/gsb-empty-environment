package rpcgssv3

import (
	"crypto/rand"
	"fmt"
	"sync"
	"time"
)

// ContextState is the lifecycle state of a registered security context.
type ContextState int

const (
	// ContextActive means the context is established and usable.
	ContextActive ContextState = 1
	// ContextRevoked means the context was destroyed/revoked and must not be
	// used.
	ContextRevoked ContextState = 2
)

// Label is a MAC security label identified by its XDR label format specifier
// and opaque label value (mirrors rpc_gss3_label).
type Label struct {
	Format uint32
	Value  []byte
}

// PrivilegeGrant is the set of canonical privilege identifiers granted to a
// principal within one application-defined privilege list
// (rpc_gss3_privs.listname).
type PrivilegeGrant struct {
	ListName string
	IDs      []uint32
}

// PrincipalClosure is the authorization closure of a context principal: the
// labels and privileges the principal is allowed to delegate to composite
// child contexts, plus the internal multi-principals it may assert.
type PrincipalClosure struct {
	// Principal is the authenticated parent principal identity.
	Principal string
	// Labels are the exact (Format, Value) labels the parent may delegate.
	Labels []Label
	// Privileges are per-list granted privilege ID sets.
	Privileges []PrivilegeGrant
	// AllowedPrincipals lists internal principals that may be asserted via a
	// Multi-Principal Assertion. Empty means no multi-principal delegation.
	AllowedPrincipals []string
}

// HasLabel reports whether l is an exact member of the label closure.
func (c PrincipalClosure) HasLabel(l Label) bool {
	for _, allowed := range c.Labels {
		if allowed.Format == l.Format && equalBytes(allowed.Value, l.Value) {
			return true
		}
	}
	return false
}

// PrivilegeIDSet returns the granted ID set for listName and true when the
// list exists in the closure.
func (c PrincipalClosure) PrivilegeIDSet(listName string) (map[uint32]bool, bool) {
	for _, grant := range c.Privileges {
		if grant.ListName == listName {
			set := make(map[uint32]bool, len(grant.IDs))
			for _, id := range grant.IDs {
				set[id] = true
			}
			return set, true
		}
	}
	return nil, false
}

// AllowsPrincipal reports whether name is in the multi-principal delegation
// list.
func (c PrincipalClosure) AllowsPrincipal(name string) bool {
	for _, allowed := range c.AllowedPrincipals {
		if allowed == name {
			return true
		}
	}
	return false
}

func equalBytes(a, b []byte) bool {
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

// ContextSpec constructs a Context.
type ContextSpec struct {
	Handle       []byte
	ParentHandle []byte
	Principal    string
	Closure      PrincipalClosure
	MinService   Service
	WindowWidth  int
}

// Context is an established RPCSEC_GSS security context identified by its
// opaque handle.
type Context struct {
	handle       []byte
	parentHandle []byte
	principal    string
	closure      PrincipalClosure
	minService   Service

	stateMu   sync.RWMutex
	state     ContextState
	createdAt time.Time
	revokedAt time.Time

	window *ReplayWindow
}

// NewContext builds a context from spec and initializes its replay window.
func NewContext(spec ContextSpec) *Context {
	minService := spec.MinService
	if !minService.Valid() {
		minService = ServiceNone
	}
	width := spec.WindowWidth
	if width <= 0 {
		width = DefaultWindowWidth
	}
	return &Context{
		handle:       append([]byte(nil), spec.Handle...),
		parentHandle: append([]byte(nil), spec.ParentHandle...),
		principal:    spec.Principal,
		closure:      spec.Closure,
		minService:   minService,
		state:        ContextActive,
		createdAt:    time.Now(),
		window:       NewReplayWindow(width),
	}
}

// Handle returns a copy of the context handle.
func (c *Context) Handle() []byte { return append([]byte(nil), c.handle...) }

// ParentHandle returns a copy of the parent handle (nil for root contexts).
func (c *Context) ParentHandle() []byte { return append([]byte(nil), c.parentHandle...) }

// Principal returns the authenticated principal identity.
func (c *Context) Principal() string { return c.principal }

// Closure returns the authorization closure. The caller must not mutate the
// returned slices in place; use the registry to derive child closures.
func (c *Context) Closure() PrincipalClosure { return c.closure }

// MinService returns the negotiated minimum service level for the context.
func (c *Context) MinService() Service { return c.minService }

// Window returns the per-handle replay window.
func (c *Context) Window() *ReplayWindow { return c.window }

// CreatedAt returns context creation time.
func (c *Context) CreatedAt() time.Time { return c.createdAt }

// RevokedAt returns the revocation time (zero if active).
func (c *Context) RevokedAt() time.Time {
	c.stateMu.RLock()
	defer c.stateMu.RUnlock()
	return c.revokedAt
}

// State returns the lifecycle state.
func (c *Context) State() ContextState {
	c.stateMu.RLock()
	defer c.stateMu.RUnlock()
	return c.state
}

// Active reports whether the context is established and not revoked.
func (c *Context) Active() bool { return c.State() == ContextActive }

func (c *Context) markRevoked() {
	c.stateMu.Lock()
	defer c.stateMu.Unlock()
	if c.state == ContextActive {
		c.state = ContextRevoked
		c.revokedAt = time.Now()
	}
}

// Registry is a concurrency-safe handle -> Context table exported to the
// gateway. It owns context lifecycle including RFC 7861 child contexts.
type Registry struct {
	mu          sync.RWMutex
	contexts    map[string]*Context
	windowWidth int
	allocator   func() []byte
}

// RegistryOption configures a Registry.
type RegistryOption func(*Registry)

// WithRegistryWindowWidth sets the replay window width for contexts created
// through CreateChild (and NewContext specs that leave width zero).
func WithRegistryWindowWidth(width int) RegistryOption {
	return func(r *Registry) { r.windowWidth = width }
}

// WithHandleAllocator injects the child-handle allocator (e.g. deterministic
// bytes in tests or crypto/rand in production).
func WithHandleAllocator(alloc func() []byte) RegistryOption {
	return func(r *Registry) { r.allocator = alloc }
}

// NewRegistry creates an empty context registry.
func NewRegistry(opts ...RegistryOption) *Registry {
	r := &Registry{
		contexts:    make(map[string]*Context),
		windowWidth: DefaultWindowWidth,
		allocator:   defaultHandleAllocator,
	}
	for _, opt := range opts {
		opt(r)
	}
	if r.allocator == nil {
		r.allocator = defaultHandleAllocator
	}
	return r
}

func defaultHandleAllocator() []byte {
	h := make([]byte, 32)
	if _, err := rand.Read(h); err != nil {
		// crypto/rand failure is catastrophic for a security gateway; fall
		// back to a time-based unique-ish handle rather than panicking.
		now := time.Now().UnixNano()
		for i := 0; i < 8; i++ {
			h[i] = byte(now >> (uint(i) * 8))
		}
	}
	return h
}

// Register inserts c. A duplicate handle returns ErrContextExists.
func (r *Registry) Register(c *Context) error {
	if c == nil {
		return fmt.Errorf("%w: nil context", ErrContextNotFound)
	}
	if len(c.handle) == 0 {
		return fmt.Errorf("register context: empty handle")
	}
	key := string(c.handle)
	r.mu.Lock()
	defer r.mu.Unlock()
	if _, exists := r.contexts[key]; exists {
		return fmt.Errorf("%w: handle=%x", ErrContextExists, c.handle)
	}
	r.contexts[key] = c
	return nil
}

// Get returns the context for handle.
func (r *Registry) Get(handle []byte) (*Context, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	c, ok := r.contexts[string(handle)]
	return c, ok
}

// RequireActive returns the context only when present and not revoked.
func (r *Registry) RequireActive(handle []byte) (*Context, error) {
	c, ok := r.Get(handle)
	if !ok {
		return nil, fmt.Errorf("%w: handle=%x", ErrContextNotFound, handle)
	}
	if !c.Active() {
		return nil, fmt.Errorf("%w: handle=%x", ErrContextRevoked, handle)
	}
	return c, nil
}

// Revoke marks the context for handle revoked (DESTROY). It returns the
// revoked context. Missing handles return ErrContextNotFound.
func (r *Registry) Revoke(handle []byte) (*Context, error) {
	r.mu.Lock()
	c, ok := r.contexts[string(handle)]
	r.mu.Unlock()
	if !ok {
		return nil, fmt.Errorf("%w: handle=%x", ErrContextNotFound, handle)
	}
	c.markRevoked()
	return c, nil
}

// Delete removes a context entirely (administrative cleanup).
func (r *Registry) Delete(handle []byte) {
	r.mu.Lock()
	defer r.mu.Unlock()
	delete(r.contexts, string(handle))
}

// Handles returns a copy of all registered handles.
func (r *Registry) Handles() [][]byte {
	r.mu.RLock()
	defer r.mu.RUnlock()
	out := make([][]byte, 0, len(r.contexts))
	for key := range r.contexts {
		out = append(out, []byte(key))
	}
	return out
}

// Count returns the number of registered contexts (including revoked).
func (r *Registry) Count() int {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return len(r.contexts)
}

// ActiveCount returns the number of active contexts.
func (r *Registry) ActiveCount() int {
	r.mu.RLock()
	contexts := make([]*Context, 0, len(r.contexts))
	for _, c := range r.contexts {
		contexts = append(contexts, c)
	}
	r.mu.RUnlock()
	n := 0
	for _, c := range contexts {
		if c.Active() {
			n++
		}
	}
	return n
}

// ChildSpec describes an RFC 7861 composite child context to create after all
// CREATE assertions have been authorized against the parent closure.
type ChildSpec struct {
	// Handle optionally pins the child handle (tests); empty allocates one.
	Handle []byte
	// Principal is the child context principal.
	Principal string
	// RequestedService is the child's negotiated minimum service.
	RequestedService Service
	// Closure is the restricted closure containing only accepted assertions.
	Closure PrincipalClosure
}

// CreateChild registers a new composite child context bound to parent.
func (r *Registry) CreateChild(parent *Context, spec ChildSpec) (*Context, error) {
	if parent == nil {
		return nil, fmt.Errorf("%w: nil parent", ErrContextNotFound)
	}
	handle := spec.Handle
	if len(handle) == 0 {
		handle = r.allocator()
	}
	if len(handle) == 0 {
		return nil, fmt.Errorf("create child: allocated empty handle")
	}
	child := NewContext(ContextSpec{
		Handle:       handle,
		ParentHandle: parent.Handle(),
		Principal:    spec.Principal,
		Closure:      spec.Closure,
		MinService:   spec.RequestedService,
		WindowWidth:  r.windowWidth,
	})
	if err := r.Register(child); err != nil {
		return nil, err
	}
	return child, nil
}
