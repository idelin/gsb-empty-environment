package rpcgssv3

import (
	"crypto/subtle"
	"fmt"
	"io"
)

// MICFunc verifies the RPCSEC_GSS MIC token in the call verifier.
//
// call is the decoded RPC call; ctx is the resolved active context (nil for
// unauthenticated/init paths, but MIC verification only runs for established
// handles); covered is the exact XDR prefix the MIC must bind
// (Call.HeaderBytes); mic is the raw verifier body token. A nil error means
// the MIC is valid.
type MICFunc func(call *Call, ctx *Context, covered []byte, mic []byte) error

// UnwrapFunc decrypts and integrity-checks a PRIVACY-protected procedure
// payload, returning the plaintext procedure arguments. seq is the credential
// sequence number bound into the Wrap token.
type UnwrapFunc func(call *Call, ctx *Context, seq uint32, sealed []byte) ([]byte, error)

// PrincipalProofFunc validates the internal-principal proof carried by a
// Multi-Principal Assertion. parent is the established parent context and
// principal/proof are the asserted identity and proof token.
type PrincipalProofFunc func(parent *Context, principal []byte, proof []byte) error

// Policy configures verification thresholds and limits.
type Policy struct {
	// MaxRecordBytes caps the reassembled record accepted by VerifyRecord
	// (defense in depth for direct callers; the Record Marking assembler
	// enforces FramePolicy.MaxMessageBytes on the streaming path). Zero
	// disables the check.
	MaxRecordBytes int

	// WindowWidth is the per-handle replay bitmap width (0 => default 64).
	WindowWidth int

	// MinService is the global floor for every authenticated message.
	MinService Service

	// MinChildService is the floor for an RPCSEC_GSS3_CREATE child's requested
	// service. Zero means MinService.
	MinChildService Service

	// RequireChannelBindings makes CREATE fail when the caller supplies no
	// transport channel binding digest.
	RequireChannelBindings bool

	// Limits bounds decoded XDR fields.
	Limits Limits
}

// DefaultPolicy returns a permissive baseline: replay window 64, no service
// floor beyond the protocol enum, channel bindings required for CREATE.
func DefaultPolicy() Policy {
	return Policy{
		MaxRecordBytes:         DefaultMaxMessageBytes,
		WindowWidth:            DefaultWindowWidth,
		MinService:             ServiceNone,
		MinChildService:        ServiceNone,
		RequireChannelBindings: true,
		Limits:                 DefaultLimits(),
	}
}

// StrictStoragePolicy returns the storage multi-tenant gateway posture:
// PRIVACY required everywhere, 64-deep replay windows and channel bindings
// mandatory for composite CREATE.
func StrictStoragePolicy() Policy {
	p := DefaultPolicy()
	p.MinService = ServicePrivacy
	p.MinChildService = ServicePrivacy
	return p
}

func (p Policy) windowWidth() int {
	if p.WindowWidth <= 0 {
		return DefaultWindowWidth
	}
	return p.WindowWidth
}

func (p Policy) childFloor() Service {
	if p.MinChildService.Valid() && p.MinChildService.Rank() > 0 {
		return p.MinChildService
	}
	return p.MinService
}

// Option per VerifyRecord call.
type Option func(*verifyOptions)

type verifyOptions struct {
	channelBindings []byte
}

// WithChannelBindings supplies the current transport channel binding digest
// (e.g. TLS exporter / peer channel hash) for CREATE binding comparison.
func WithChannelBindings(digest []byte) Option {
	return func(o *verifyOptions) { o.channelBindings = append([]byte(nil), digest...) }
}

// Action identifies the dispatched RPCSEC_GSS operation.
type Action int

const (
	// ActionUnknown is the zero value.
	ActionUnknown Action = iota
	// ActionInit is a context-initiation token exchange (gateway completes GSS).
	ActionInit
	// ActionContinueInit is a continued context-initiation exchange.
	ActionContinueInit
	// ActionList is the RFC 7861 LIST operation.
	ActionList
	// ActionData is a protected business data call.
	ActionData
	// ActionCreate is an RPCSEC_GSS3_CREATE composite context creation.
	ActionCreate
	// ActionDestroy is a context destruction.
	ActionDestroy
)

// String returns the action name.
func (a Action) String() string {
	switch a {
	case ActionInit:
		return "INIT"
	case ActionContinueInit:
		return "CONTINUE_INIT"
	case ActionList:
		return "LIST"
	case ActionData:
		return "DATA"
	case ActionCreate:
		return "CREATE"
	case ActionDestroy:
		return "DESTROY"
	default:
		return "UNKNOWN"
	}
}

// Decision is the result of verifying one RPC record. On success the relevant
// parsed artifacts and (for CREATE) the newly registered child are populated.
type Decision struct {
	Action Action
	Call   *Call

	// Context is the resolved handle context for DATA/CREATE(parent)/DESTROY.
	Context *Context

	Seq     uint32
	Service Service

	// Payload is the business procedure arguments after any PRIVACY unwrap.
	// It is only populated after every replay/MIC/service gate passed.
	Payload []byte

	// Create is the parsed CREATE request (ActionCreate).
	Create *CreateRequest

	// Child is the registered composite child context (ActionCreate).
	Child *Context

	// RestrictedClosure is the parent-closure subset accepted for the child.
	RestrictedClosure PrincipalClosure

	// Destroyed is the revoked context (ActionDestroy).
	Destroyed *Context
}

// Verifier is the RPCSEC_GSSv3 verification engine. All cryptographic mechanism
// work is delegated to injected callbacks; the package itself only uses the
// Go standard library for framing, XDR, replay and policy decisions.
type Verifier struct {
	Registry *Registry
	Policy   Policy

	// VerifyMIC is required for DATA/CREATE/DESTROY.
	VerifyMIC MICFunc
	// Unwrap is required when a verified message carries service=PRIVACY.
	Unwrap UnwrapFunc
	// VerifyPrincipalProof is required when a CREATE contains a
	// Multi-Principal Assertion.
	VerifyPrincipalProof PrincipalProofFunc
}

// NewVerifier builds a Verifier. mic may be supplied here or assigned later.
func NewVerifier(reg *Registry, policy Policy, mic MICFunc) *Verifier {
	if reg == nil {
		reg = NewRegistry(WithRegistryWindowWidth(policy.windowWidth()))
	}
	return &Verifier{
		Registry:  reg,
		Policy:    policy,
		VerifyMIC: mic,
	}
}

// VerifyRecord runs the full verification pipeline over one reassembled RPC
// record. The pipeline order is:
//  1. strict XDR/RPC/credential parsing and enum validation;
//  2. MAXSEQ range check;
//  3. context resolution (established + not revoked);
//  4. service downgrade floor;
//  5. injected MIC verification over the exact header prefix;
//  6. per-handle sliding replay window commit (before payload unpack);
//  7. optional PRIVACY unwrap and operation-specific authorization.
func (v *Verifier) VerifyRecord(record []byte, opts ...Option) (*Decision, error) {
	if v == nil {
		return nil, fmt.Errorf("verifier: nil receiver")
	}
	if len(record) == 0 {
		return nil, ErrShortMessage
	}
	if v.Policy.MaxRecordBytes > 0 && len(record) > v.Policy.MaxRecordBytes {
		return nil, fmt.Errorf("%w: record=%d limit=%d",
			ErrMessageTooLarge, len(record), v.Policy.MaxRecordBytes)
	}
	if v.Registry == nil {
		v.Registry = NewRegistry(WithRegistryWindowWidth(v.Policy.windowWidth()))
	}

	call, err := ParseCallWithLimits(record, v.Policy.Limits)
	if err != nil {
		return nil, err
	}

	options := &verifyOptions{}
	for _, opt := range opts {
		opt(options)
	}

	// MAXSEQ is a wire-level rule applied to every credential sequence.
	if err := ValidateSequence(call.Cred.Seq); err != nil {
		return nil, err
	}

	decision := &Decision{
		Call:    call,
		Seq:     call.Cred.Seq,
		Service: call.Cred.Service,
	}

	switch call.Cred.Proc {
	case GSSProcInit:
		decision.Action = ActionInit
		return decision, nil
	case GSSProcContinueInit:
		decision.Action = ActionContinueInit
		return decision, nil
	case GSSProcList:
		decision.Action = ActionList
		return decision, nil
	case GSSProcData:
		return v.verifyData(decision, call)
	case GSSProcDestroy:
		return v.verifyDestroy(decision, call)
	case GSSProcCreate:
		return v.verifyCreate(decision, call, options)
	default:
		return nil, fmt.Errorf("%w: gss_proc=%d", ErrUnknownGSSProc, call.Cred.Proc)
	}
}

// VerifyStream reads one Record Marking record from r and verifies it.
func (v *Verifier) VerifyStream(r io.Reader, framePolicy FramePolicy, opts ...Option) (*Decision, error) {
	record, err := ReadRecord(r, framePolicy)
	if err != nil {
		return nil, err
	}
	return v.VerifyRecord(record, opts...)
}

// authenticate runs context resolution, service floor, MIC and replay gates
// for an established-handle operation.
func (v *Verifier) authenticate(call *Call) (*Context, error) {
	if v.VerifyMIC == nil {
		return nil, ErrMICVerifierMissing
	}
	if len(call.Cred.Handle) == 0 {
		return nil, fmt.Errorf("%w: empty handle for %s", ErrContextNotFound, call.Cred.Proc)
	}
	ctx, err := v.Registry.RequireActive(call.Cred.Handle)
	if err != nil {
		return nil, err
	}

	required := maxService(v.Policy.MinService, ctx.MinService())
	if call.Cred.Service.Rank() < required.Rank() {
		return nil, fmt.Errorf("%w: handle=%x got=%s required=%s (ctx=%s policy=%s)",
			ErrServiceDowngrade, call.Cred.Handle, call.Cred.Service, required,
			ctx.MinService(), v.Policy.MinService)
	}

	if err := v.VerifyMIC(call, ctx, call.HeaderBytes, call.VerfBody); err != nil {
		return nil, fmt.Errorf("%w: handle=%x seq=%d: %v",
			ErrMICVerification, call.Cred.Handle, call.Cred.Seq, err)
	}

	// Replay window commit happens only after the MIC authenticates the
	// sequence/handle/header, and before any business payload unpack.
	if err := ctx.Window().CheckAndUpdate(call.Cred.Seq); err != nil {
		return nil, err
	}
	return ctx, nil
}

// unpackPayload applies the injected Wrap callback for PRIVACY messages. It
// must only be called after authenticate committed the sequence.
func (v *Verifier) unpackPayload(call *Call, ctx *Context) ([]byte, error) {
	if call.Cred.Service != ServicePrivacy {
		return call.Args, nil
	}
	if v.Unwrap == nil {
		return nil, ErrUnwrapMissing
	}
	plain, err := v.Unwrap(call, ctx, call.Cred.Seq, call.Args)
	if err != nil {
		return nil, fmt.Errorf("%w: seq=%d: %v", ErrUnwrapFailed, call.Cred.Seq, err)
	}
	return plain, nil
}

func (v *Verifier) verifyData(decision *Decision, call *Call) (*Decision, error) {
	ctx, err := v.authenticate(call)
	if err != nil {
		return nil, err
	}
	payload, err := v.unpackPayload(call, ctx)
	if err != nil {
		return nil, err
	}
	decision.Action = ActionData
	decision.Context = ctx
	decision.Payload = payload
	return decision, nil
}

func (v *Verifier) verifyDestroy(decision *Decision, call *Call) (*Decision, error) {
	ctx, err := v.authenticate(call)
	if err != nil {
		return nil, err
	}
	// The credential handle is the context named for destruction; the MIC
	// binds that handle bytes and the window validates the sequence, so a
	// forged DESTROY for another handle cannot pass.
	destroyed, err := v.Registry.Revoke(call.Cred.Handle)
	if err != nil {
		return nil, err
	}
	decision.Action = ActionDestroy
	decision.Context = ctx
	decision.Destroyed = destroyed
	return decision, nil
}

func (v *Verifier) verifyCreate(decision *Decision, call *Call, options *verifyOptions) (*Decision, error) {
	parent, err := v.authenticate(call)
	if err != nil {
		return nil, err
	}

	rawArgs, err := v.unpackPayload(call, parent)
	if err != nil {
		return nil, err
	}

	req, err := ParseCreateRequest(rawArgs, v.Policy.Limits)
	if err != nil {
		return nil, err
	}

	// The CREATE arguments must be bound to the credential (parent) handle.
	if !equalBytes(req.ParentHandle, call.Cred.Handle) {
		return nil, fmt.Errorf("%w: args_parent=%x cred_handle=%x",
			ErrParentHandleMismatch, req.ParentHandle, call.Cred.Handle)
	}

	// Channel bindings must equal the current transport channel digest.
	if v.Policy.RequireChannelBindings && len(options.channelBindings) == 0 {
		return nil, ErrChannelBindingMissing
	}
	if len(options.channelBindings) > 0 || len(req.ChannelBindings) > 0 {
		if subtle.ConstantTimeCompare(req.ChannelBindings, options.channelBindings) != 1 {
			return nil, fmt.Errorf("%w: create_cb_len=%d transport_cb_len=%d",
				ErrChannelBindingMismatch, len(req.ChannelBindings), len(options.channelBindings))
		}
	}

	// The child's requested service cannot fall below the policy/parent floor.
	childRequired := maxService(v.Policy.childFloor(), parent.MinService())
	if req.Service.Rank() < childRequired.Rank() {
		return nil, fmt.Errorf("%w: create requested=%s required=%s",
			ErrServiceDowngrade, req.Service, childRequired)
	}

	closure, err := v.authorizeAssertions(parent, req)
	if err != nil {
		return nil, err
	}

	child, err := v.Registry.CreateChild(parent, ChildSpec{
		Principal:        parent.Principal(),
		RequestedService: req.Service,
		Closure:          closure,
	})
	if err != nil {
		return nil, err
	}

	decision.Action = ActionCreate
	decision.Context = parent
	decision.Create = req
	decision.Child = child
	decision.RestrictedClosure = closure
	return decision, nil
}

// authorizeAssertions enforces the subset rule: every requested label and
// privilege must be a strict member of the parent principal's authorized
// closure, and every multi-principal assertion needs a valid proof and
// delegation membership. It returns the restricted closure for the child.
func (v *Verifier) authorizeAssertions(parent *Context, req *CreateRequest) (PrincipalClosure, error) {
	restricted := PrincipalClosure{Principal: parent.Principal()}
	for _, assertion := range req.Assertions {
		switch assertion.Type {
		case AssertionLabel:
			requested := Label{Format: assertion.Label.Format, Value: assertion.Label.Label}
			if !parent.Closure().HasLabel(requested) {
				return PrincipalClosure{}, fmt.Errorf("%w: format=%d label=%x",
					ErrLabelNotAuthorized, requested.Format, requested.Value)
			}
			restricted.Labels = append(restricted.Labels, Label{
				Format: requested.Format,
				Value:  append([]byte(nil), requested.Value...),
			})

		case AssertionPrivilege:
			grant := assertion.Privilege
			allowedSet, ok := parent.Closure().PrivilegeIDSet(grant.ListName)
			if !ok {
				return PrincipalClosure{}, fmt.Errorf("%w: unknown list %q",
					ErrPrivilegeNotAuthorized, grant.ListName)
			}
			for _, id := range grant.IDs {
				if !allowedSet[id] {
					return PrincipalClosure{}, fmt.Errorf("%w: list=%q id=%d",
						ErrPrivilegeNotAuthorized, grant.ListName, id)
				}
			}
			restricted.Privileges = append(restricted.Privileges, PrivilegeGrant{
				ListName: grant.ListName,
				IDs:      append([]uint32(nil), grant.IDs...),
			})

		case AssertionMultiPrincipal:
			mp := assertion.MultiPrincipal
			name := string(mp.Principal)
			if len(parent.Closure().AllowedPrincipals) > 0 &&
				!parent.Closure().AllowsPrincipal(name) {
				return PrincipalClosure{}, fmt.Errorf("%w: principal=%q",
					ErrMultiPrincipalDenied, name)
			}
			if v.VerifyPrincipalProof == nil {
				return PrincipalClosure{}, ErrPrincipalProofMissing
			}
			if err := v.VerifyPrincipalProof(parent, mp.Principal, mp.Proof); err != nil {
				return PrincipalClosure{}, fmt.Errorf("%w: principal=%q: %v",
					ErrPrincipalProofInvalid, name, err)
			}
			restricted.AllowedPrincipals = append(restricted.AllowedPrincipals, name)

		default:
			return PrincipalClosure{}, fmt.Errorf("%w: %d", ErrUnknownAssertion, assertion.Type)
		}
	}
	return restricted, nil
}
