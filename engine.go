package cilium

import (
	"errors"
	"fmt"
	"net"
	"sort"
	"sync"
	"sync/atomic"
)

var (
	ErrEndpointExists   = errors.New("cilium: endpoint already exists")
	ErrEndpointNotFound = errors.New("cilium: endpoint not found")
	ErrPolicyExists     = errors.New("cilium: policy already exists")
	ErrPolicyNotFound   = errors.New("cilium: policy not found")
	ErrInvalidEndpoint  = errors.New("cilium: invalid endpoint")
)

// PolicyRevision is a monotonically increasing published policy version.
type PolicyRevision uint64

func (revision PolicyRevision) String() string {
	return fmt.Sprintf("%d", uint64(revision))
}

// Decision is the result of one direction of policy evaluation.
type Decision struct {
	Verdict         Verdict
	Revision        PolicyRevision
	DefaultDeny     bool
	Matched         bool
	PeerIdentity    Identity
	EndpointFound   bool
	EvaluatedEgress bool
}

// Allowed reports whether the flow is permitted.
func (decision Decision) Allowed() bool {
	return decision.Verdict.Allowed()
}

// Endpoint is a locally managed endpoint.
type Endpoint struct {
	ID       string
	Labels   LabelSet
	IPs      []net.IP
	Identity Identity
}

// Clone returns a deep copy of the endpoint.
func (endpoint *Endpoint) Clone() *Endpoint {
	if endpoint == nil {
		return nil
	}
	out := &Endpoint{
		ID:       endpoint.ID,
		Labels:   endpoint.Labels.Clone(),
		Identity: endpoint.Identity,
		IPs:      make([]net.IP, len(endpoint.IPs)),
	}
	for i, ip := range endpoint.IPs {
		out.IPs[i] = append(net.IP(nil), ip...)
	}
	return out
}

// EndpointPolicy is the compiled, immutable policy view for one endpoint.
type EndpointPolicy struct {
	EndpointID string
	Identity   Identity
	Revision   PolicyRevision
	Ingress    *PolicyMap
	Egress     *PolicyMap
}

// EvaluateIngress evaluates a source identity against the compiled ingress
// table.
func (policy *EndpointPolicy) EvaluateIngress(source Identity, protocol Protocol, port uint16) Verdict {
	if policy == nil {
		return VerdictDeny
	}
	return policy.Ingress.Lookup(source, protocol, port)
}

// EvaluateEgress evaluates a destination identity against the compiled egress
// table.
func (policy *EndpointPolicy) EvaluateEgress(destination Identity, protocol Protocol, port uint16) Verdict {
	if policy == nil {
		return VerdictDeny
	}
	return policy.Egress.Lookup(destination, protocol, port)
}

type snapshot struct {
	revision  PolicyRevision
	endpoints map[string]*EndpointPolicy
	ipcache   *IPCache
}

// Engine owns the identity allocator, endpoint registry, policy store, and the
// currently published policy snapshot. Writers are serialized; readers use a
// lock-free atomic snapshot.
type Engine struct {
	mu        sync.Mutex
	allocator *IdentityAllocator
	endpoints map[string]*Endpoint
	policies  map[string]*CiliumNetworkPolicy
	current   atomic.Pointer[snapshot]

	// beforePublish is an internal test seam invoked after a new snapshot has
	// been fully built but immediately before the atomic swap.
	beforePublish func()
}

// NewEngine creates an engine with a fresh identity allocator.
func NewEngine() *Engine {
	return NewEngineWithAllocator(NewIdentityAllocator())
}

// NewEngineWithAllocator creates an engine using allocator.
func NewEngineWithAllocator(allocator *IdentityAllocator) *Engine {
	if allocator == nil {
		allocator = NewIdentityAllocator()
	}
	engine := &Engine{
		allocator: allocator,
		endpoints: make(map[string]*Endpoint),
		policies:  make(map[string]*CiliumNetworkPolicy),
	}
	engine.current.Store(&snapshot{
		endpoints: make(map[string]*EndpointPolicy),
		ipcache:   NewIPCache(),
	})
	return engine
}

// Allocator exposes the identity allocator used by the engine.
func (engine *Engine) Allocator() *IdentityAllocator {
	if engine == nil {
		return nil
	}
	return engine.allocator
}

// Revision returns the currently published revision.
func (engine *Engine) Revision() PolicyRevision {
	if engine == nil {
		return 0
	}
	current := engine.current.Load()
	if current == nil {
		return 0
	}
	return current.revision
}

// AddEndpoint registers an endpoint and optionally one or more IPs.
func (engine *Engine) AddEndpoint(id string, labels LabelSet, ips ...net.IP) (*Endpoint, error) {
	if engine == nil {
		return nil, errors.New("cilium: nil engine")
	}
	if id == "" {
		return nil, fmt.Errorf("%w: empty ID", ErrInvalidEndpoint)
	}
	for _, ip := range ips {
		if ip == nil || ip.To16() == nil {
			return nil, fmt.Errorf("%w: bad IP", ErrInvalidEndpoint)
		}
	}

	engine.mu.Lock()
	defer engine.mu.Unlock()
	if _, exists := engine.endpoints[id]; exists {
		return nil, ErrEndpointExists
	}

	identity, err := engine.allocator.Allocate(labels)
	if err != nil {
		return nil, err
	}
	endpoint := &Endpoint{
		ID:       id,
		Labels:   labels.Clone(),
		Identity: identity,
		IPs:      cloneIPs(ips),
	}
	engine.endpoints[id] = endpoint

	if _, err := engine.publishLocked(nil); err != nil {
		delete(engine.endpoints, id)
		_ = engine.allocator.Release(identity)
		return nil, err
	}
	return endpoint.Clone(), nil
}

// RegisterEndpoint is a convenience wrapper around AddEndpoint.
func (engine *Engine) RegisterEndpoint(endpoint *Endpoint) (*Endpoint, error) {
	if endpoint == nil {
		return nil, fmt.Errorf("%w: nil endpoint", ErrInvalidEndpoint)
	}
	return engine.AddEndpoint(endpoint.ID, endpoint.Labels, endpoint.IPs...)
}

// UpdateEndpoint replaces labels and optionally IPs. When ips is omitted the
// existing addresses are retained.
func (engine *Engine) UpdateEndpoint(id string, labels LabelSet, ips ...net.IP) error {
	if engine == nil {
		return errors.New("cilium: nil engine")
	}
	engine.mu.Lock()
	defer engine.mu.Unlock()

	previous, ok := engine.endpoints[id]
	if !ok {
		return ErrEndpointNotFound
	}
	for _, ip := range ips {
		if ip == nil || ip.To16() == nil {
			return fmt.Errorf("%w: bad IP", ErrInvalidEndpoint)
		}
	}

	identity, err := engine.allocator.Allocate(labels)
	if err != nil {
		return err
	}
	replacement := &Endpoint{
		ID:       id,
		Labels:   labels.Clone(),
		Identity: identity,
		IPs:      previous.IPs,
	}
	if len(ips) > 0 {
		replacement.IPs = cloneIPs(ips)
	}
	engine.endpoints[id] = replacement

	if _, err := engine.publishLocked(nil); err != nil {
		engine.endpoints[id] = previous
		_ = engine.allocator.Release(identity)
		return err
	}
	_ = engine.allocator.Release(previous.Identity)
	return nil
}

// UpdateEndpointLabels changes only endpoint labels.
func (engine *Engine) UpdateEndpointLabels(id string, labels LabelSet) error {
	return engine.UpdateEndpoint(id, labels)
}

// RemoveEndpoint unregisters an endpoint.
func (engine *Engine) RemoveEndpoint(id string) error {
	if engine == nil {
		return errors.New("cilium: nil engine")
	}
	engine.mu.Lock()
	defer engine.mu.Unlock()

	endpoint, ok := engine.endpoints[id]
	if !ok {
		return ErrEndpointNotFound
	}
	delete(engine.endpoints, id)
	if _, err := engine.publishLocked(nil); err != nil {
		engine.endpoints[id] = endpoint
		return err
	}
	_ = engine.allocator.Release(endpoint.Identity)
	return nil
}

// GetEndpoint returns a copy of a registered endpoint.
func (engine *Engine) GetEndpoint(id string) (*Endpoint, bool) {
	if engine == nil {
		return nil, false
	}
	engine.mu.Lock()
	defer engine.mu.Unlock()
	endpoint, ok := engine.endpoints[id]
	if !ok {
		return nil, false
	}
	return endpoint.Clone(), true
}

// Endpoints returns copies of all registered endpoints.
func (engine *Engine) Endpoints() []*Endpoint {
	if engine == nil {
		return nil
	}
	engine.mu.Lock()
	defer engine.mu.Unlock()
	ids := make([]string, 0, len(engine.endpoints))
	for id := range engine.endpoints {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	out := make([]*Endpoint, 0, len(ids))
	for _, id := range ids {
		out = append(out, engine.endpoints[id].Clone())
	}
	return out
}

// UpsertPolicy adds or replaces a policy and publishes a new revision. Only
// endpoints selected by the old or new version are recompiled.
func (engine *Engine) UpsertPolicy(policy *CiliumNetworkPolicy) (PolicyRevision, error) {
	if engine == nil {
		return 0, errors.New("cilium: nil engine")
	}
	if err := policy.Validate(); err != nil {
		return 0, err
	}
	stored := policy.Clone()

	engine.mu.Lock()
	defer engine.mu.Unlock()

	previous := engine.policies[stored.Name]
	affected := make(map[string]struct{})
	engine.markSelectedLocked(previous, affected)
	engine.markSelectedLocked(stored, affected)
	engine.policies[stored.Name] = stored

	revision, err := engine.publishLocked(affected)
	if err != nil {
		if previous == nil {
			delete(engine.policies, stored.Name)
		} else {
			engine.policies[stored.Name] = previous
		}
		return 0, err
	}
	return revision, nil
}

// AddPolicy is an alias for UpsertPolicy.
func (engine *Engine) AddPolicy(policy *CiliumNetworkPolicy) (PolicyRevision, error) {
	return engine.UpsertPolicy(policy)
}

// DeletePolicy removes a policy and republishes a new revision.
func (engine *Engine) DeletePolicy(name string) (PolicyRevision, error) {
	if engine == nil {
		return 0, errors.New("cilium: nil engine")
	}
	engine.mu.Lock()
	defer engine.mu.Unlock()

	previous, ok := engine.policies[name]
	if !ok {
		return engine.Revision(), ErrPolicyNotFound
	}
	affected := make(map[string]struct{})
	engine.markSelectedLocked(previous, affected)
	delete(engine.policies, name)

	revision, err := engine.publishLocked(affected)
	if err != nil {
		engine.policies[name] = previous
		return 0, err
	}
	return revision, nil
}

// ReplacePolicies atomically replaces the complete policy set with one new
// revision.
func (engine *Engine) ReplacePolicies(policies []*CiliumNetworkPolicy) (PolicyRevision, error) {
	if engine == nil {
		return 0, errors.New("cilium: nil engine")
	}
	replacement := make(map[string]*CiliumNetworkPolicy, len(policies))
	for _, policy := range policies {
		if err := policy.Validate(); err != nil {
			return 0, err
		}
		if _, exists := replacement[policy.Name]; exists {
			return 0, fmt.Errorf("cilium: duplicate policy %q", policy.Name)
		}
		replacement[policy.Name] = policy.Clone()
	}

	engine.mu.Lock()
	defer engine.mu.Unlock()

	affected := make(map[string]struct{})
	for _, policy := range engine.policies {
		engine.markSelectedLocked(policy, affected)
	}
	for _, policy := range replacement {
		engine.markSelectedLocked(policy, affected)
	}
	previous := engine.policies
	engine.policies = replacement

	revision, err := engine.publishLocked(affected)
	if err != nil {
		engine.policies = previous
		return 0, err
	}
	return revision, nil
}

// SetPolicies is an alias for ReplacePolicies.
func (engine *Engine) SetPolicies(policies []*CiliumNetworkPolicy) (PolicyRevision, error) {
	return engine.ReplacePolicies(policies)
}

// GetPolicy returns a copy of a stored policy.
func (engine *Engine) GetPolicy(name string) (*CiliumNetworkPolicy, bool) {
	if engine == nil {
		return nil, false
	}
	engine.mu.Lock()
	defer engine.mu.Unlock()
	policy, ok := engine.policies[name]
	if !ok {
		return nil, false
	}
	return policy.Clone(), true
}

// Policies returns copies of all stored policies.
func (engine *Engine) Policies() []*CiliumNetworkPolicy {
	if engine == nil {
		return nil
	}
	engine.mu.Lock()
	defer engine.mu.Unlock()
	names := make([]string, 0, len(engine.policies))
	for name := range engine.policies {
		names = append(names, name)
	}
	sort.Strings(names)
	out := make([]*CiliumNetworkPolicy, 0, len(names))
	for _, name := range names {
		out = append(out, engine.policies[name].Clone())
	}
	return out
}

// EndpointPolicy returns the currently published compiled map for endpointID.
func (engine *Engine) EndpointPolicy(endpointID string) (*EndpointPolicy, PolicyRevision, bool) {
	if engine == nil {
		return nil, 0, false
	}
	current := engine.current.Load()
	if current == nil {
		return nil, 0, false
	}
	policy, ok := current.endpoints[endpointID]
	if !ok {
		return nil, current.revision, false
	}
	copyPolicy := *policy
	return &copyPolicy, current.revision, true
}

// IPCache returns a copy of the published IPCache used by the current
// revision.
func (engine *Engine) IPCache() *IPCache {
	if engine == nil {
		return NewIPCache()
	}
	current := engine.current.Load()
	if current == nil {
		return NewIPCache()
	}
	return current.ipcache.Clone()
}

// Evaluate evaluates the egress direction from srcEndpoint to dstIP.
func (engine *Engine) Evaluate(srcEndpoint *Endpoint, dstIP net.IP, protocol Protocol, port uint16) Decision {
	if srcEndpoint == nil {
		return Decision{Verdict: VerdictDeny}
	}
	return engine.EvaluateEgressByID(srcEndpoint.ID, dstIP, protocol, port)
}

// EvaluateEgressByID evaluates egress for a registered endpoint ID.
func (engine *Engine) EvaluateEgressByID(endpointID string, dstIP net.IP, protocol Protocol, port uint16) Decision {
	current := engine.snapshotOrNil()
	if current == nil {
		return Decision{Verdict: VerdictDeny}
	}
	endpointPolicy, ok := current.endpoints[endpointID]
	if !ok {
		return Decision{Verdict: VerdictDeny, Revision: current.revision}
	}
	peerIdentity := current.ipcache.LookupOrDefault(dstIP, IdentityWorld)
	verdict, matched := endpointPolicy.Egress.LookupWithMatch(peerIdentity, protocol, port)
	return Decision{
		Verdict:         verdict,
		Revision:        current.revision,
		DefaultDeny:     endpointPolicy.Egress.DefaultDeny(),
		Matched:         matched,
		PeerIdentity:    peerIdentity,
		EndpointFound:   true,
		EvaluatedEgress: true,
	}
}

// EvaluateIngress evaluates traffic arriving at dstEndpoint from srcIP.
func (engine *Engine) EvaluateIngress(dstEndpoint *Endpoint, srcIP net.IP, protocol Protocol, port uint16) Decision {
	if dstEndpoint == nil {
		return Decision{Verdict: VerdictDeny}
	}
	return engine.EvaluateIngressByID(dstEndpoint.ID, srcIP, protocol, port)
}

// EvaluateIngressByID evaluates ingress for a registered endpoint ID.
func (engine *Engine) EvaluateIngressByID(endpointID string, srcIP net.IP, protocol Protocol, port uint16) Decision {
	current := engine.snapshotOrNil()
	if current == nil {
		return Decision{Verdict: VerdictDeny}
	}
	endpointPolicy, ok := current.endpoints[endpointID]
	if !ok {
		return Decision{Verdict: VerdictDeny, Revision: current.revision}
	}
	peerIdentity := current.ipcache.LookupOrDefault(srcIP, IdentityWorld)
	verdict, matched := endpointPolicy.Ingress.LookupWithMatch(peerIdentity, protocol, port)
	return Decision{
		Verdict:       verdict,
		Revision:      current.revision,
		DefaultDeny:   endpointPolicy.Ingress.DefaultDeny(),
		Matched:       matched,
		PeerIdentity:  peerIdentity,
		EndpointFound: true,
	}
}

// LookupIdentity resolves an IP through the published IPCache.
func (engine *Engine) LookupIdentity(ip net.IP) (Identity, bool) {
	current := engine.snapshotOrNil()
	if current == nil {
		return IdentityAny, false
	}
	return current.ipcache.Lookup(ip)
}

func (engine *Engine) snapshotOrNil() *snapshot {
	if engine == nil {
		return nil
	}
	return engine.current.Load()
}

func (engine *Engine) markSelectedLocked(policy *CiliumNetworkPolicy, affected map[string]struct{}) {
	if policy == nil {
		return
	}
	for id, endpoint := range engine.endpoints {
		if policy.EndpointSelector.Matches(endpoint.Labels) {
			affected[id] = struct{}{}
		}
	}
}

func (engine *Engine) publishLocked(affected map[string]struct{}) (PolicyRevision, error) {
	previous := engine.current.Load()
	revision := PolicyRevision(1)
	if previous != nil {
		revision = previous.revision + 1
	}

	ipcache, cidrIdentities, err := engine.buildIPCacheLocked()
	if err != nil {
		return 0, err
	}

	next := &snapshot{
		revision:  revision,
		endpoints: make(map[string]*EndpointPolicy, len(engine.endpoints)),
		ipcache:   ipcache,
	}

	ids := make([]string, 0, len(engine.endpoints))
	for id := range engine.endpoints {
		ids = append(ids, id)
	}
	sort.Strings(ids)

	for _, id := range ids {
		endpoint := engine.endpoints[id]
		recompile := affected == nil
		if !recompile {
			_, recompile = affected[id]
		}
		if !recompile && previous != nil {
			if existing, ok := previous.endpoints[id]; ok {
				copyPolicy := *existing
				copyPolicy.Revision = revision
				next.endpoints[id] = &copyPolicy
				continue
			}
		}
		compiled, err := engine.compileEndpointLocked(endpoint, cidrIdentities)
		if err != nil {
			return 0, err
		}
		compiled.Revision = revision
		next.endpoints[id] = compiled
	}

	if engine.beforePublish != nil {
		engine.beforePublish()
	}
	engine.current.Store(next)
	engine.allocator.ReclaimUnreferenced(func(labels LabelSet) bool {
		cidr, ok := labels["reserved:cidr"]
		if !ok {
			return false
		}
		_, active := cidrIdentities[cidr]
		return !active
	})
	return revision, nil
}

func (engine *Engine) buildIPCacheLocked() (*IPCache, map[string]Identity, error) {
	cache := NewIPCache()
	cidrIdentities := make(map[string]Identity)
	names := make([]string, 0, len(engine.policies))
	for name := range engine.policies {
		names = append(names, name)
	}
	sort.Strings(names)

	for _, name := range names {
		policy := engine.policies[name]
		for _, rule := range policy.Ingress {
			if err := engine.addPeerCIDRsLocked(cache, cidrIdentities, rule.From); err != nil {
				return nil, nil, fmt.Errorf("policy %q ingress: %w", name, err)
			}
		}
		for _, rule := range policy.Egress {
			if err := engine.addPeerCIDRsLocked(cache, cidrIdentities, rule.To); err != nil {
				return nil, nil, fmt.Errorf("policy %q egress: %w", name, err)
			}
		}
	}

	endpointIDs := make([]string, 0, len(engine.endpoints))
	for id := range engine.endpoints {
		endpointIDs = append(endpointIDs, id)
	}
	sort.Strings(endpointIDs)
	for _, id := range endpointIDs {
		endpoint := engine.endpoints[id]
		for _, ip := range endpoint.IPs {
			if err := cache.InsertIP(ip, endpoint.Identity); err != nil {
				return nil, nil, err
			}
		}
	}
	return cache, cidrIdentities, nil
}

func (engine *Engine) addPeerCIDRsLocked(cache *IPCache, identities map[string]Identity, peers []Peer) error {
	for _, peer := range peers {
		for _, selector := range peer.CIDRs {
			prefixes, err := CIDRMinusExcept(selector.CIDR, selector.Except)
			if err != nil {
				return err
			}
			for _, prefix := range prefixes {
				canonical := prefix.String()
				identity, ok := identities[canonical]
				if !ok {
					identity, err = engine.allocator.Ensure(CIDRLabels(canonical))
					if err != nil {
						return err
					}
					identities[canonical] = identity
				}
				if err := cache.Insert(prefix, identity); err != nil {
					return err
				}
			}
		}
	}
	return nil
}

func (engine *Engine) compileEndpointLocked(endpoint *Endpoint, cidrIdentities map[string]Identity) (*EndpointPolicy, error) {
	ingressDefaultDeny := false
	egressDefaultDeny := false
	ingressConstraints := make([]policyConstraint, 0)
	egressConstraints := make([]policyConstraint, 0)

	names := make([]string, 0, len(engine.policies))
	for name := range engine.policies {
		names = append(names, name)
	}
	sort.Strings(names)

	for _, name := range names {
		policy := engine.policies[name]
		if !policy.EndpointSelector.Matches(endpoint.Labels) {
			continue
		}
		if policy.Ingress != nil {
			ingressDefaultDeny = true
			for _, rule := range policy.Ingress {
				identities, err := engine.resolvePeersLocked(rule.From, cidrIdentities)
				if err != nil {
					return nil, fmt.Errorf("policy %q ingress: %w", name, err)
				}
				ports, err := compilePortRules(rule.ToPorts)
				if err != nil {
					return nil, fmt.Errorf("policy %q ingress: %w", name, err)
				}
				ingressConstraints = appendConstraints(ingressConstraints, identities, ports, rule.Action.verdict())
			}
		}
		if policy.Egress != nil {
			egressDefaultDeny = true
			for _, rule := range policy.Egress {
				identities, err := engine.resolvePeersLocked(rule.To, cidrIdentities)
				if err != nil {
					return nil, fmt.Errorf("policy %q egress: %w", name, err)
				}
				ports, err := compilePortRules(rule.ToPorts)
				if err != nil {
					return nil, fmt.Errorf("policy %q egress: %w", name, err)
				}
				egressConstraints = appendConstraints(egressConstraints, identities, ports, rule.Action.verdict())
			}
		}
	}

	return &EndpointPolicy{
		EndpointID: endpoint.ID,
		Identity:   endpoint.Identity,
		Ingress:    compilePolicyMap(ingressDefaultDeny, ingressConstraints),
		Egress:     compilePolicyMap(egressDefaultDeny, egressConstraints),
	}, nil
}

func (engine *Engine) resolvePeersLocked(peers []Peer, cidrIdentities map[string]Identity) (map[Identity]struct{}, error) {
	identities := make(map[Identity]struct{})
	if len(peers) == 0 {
		identities[IdentityAny] = struct{}{}
		return identities, nil
	}

	endpointIDs := make([]string, 0, len(engine.endpoints))
	for id := range engine.endpoints {
		endpointIDs = append(endpointIDs, id)
	}
	sort.Strings(endpointIDs)

	for _, peer := range peers {
		if peer.Selector == nil && len(peer.CIDRs) == 0 {
			identities[IdentityAny] = struct{}{}
			continue
		}
		if peer.Selector != nil && peer.Selector.Empty() {
			identities[IdentityAny] = struct{}{}
			continue
		}
		if peer.Selector != nil {
			for _, id := range endpointIDs {
				endpoint := engine.endpoints[id]
				if peer.Selector.Matches(endpoint.Labels) {
					identities[endpoint.Identity] = struct{}{}
				}
			}
		}
		for _, selector := range peer.CIDRs {
			prefixes, err := CIDRMinusExcept(selector.CIDR, selector.Except)
			if err != nil {
				return nil, err
			}
			for _, prefix := range prefixes {
				canonical := prefix.String()
				identity, ok := cidrIdentities[canonical]
				if !ok {
					identity, err = engine.allocator.Ensure(CIDRLabels(canonical))
					if err != nil {
						return nil, err
					}
					cidrIdentities[canonical] = identity
				}
				identities[identity] = struct{}{}
			}
		}
	}
	return identities, nil
}

type protocolPortConstraint struct {
	protocol Protocol
	ports    []portInterval
}

func compilePortRules(rules []PortRule) ([]protocolPortConstraint, error) {
	if len(rules) == 0 {
		return []protocolPortConstraint{{protocol: ProtocolAny, ports: []portInterval{{start: 0, end: 65535}}}}, nil
	}
	out := make([]protocolPortConstraint, 0, len(rules))
	for _, rule := range rules {
		ports, err := normalizePortRanges(rule.Ports)
		if err != nil {
			return nil, err
		}
		out = append(out, protocolPortConstraint{protocol: rule.Protocol, ports: ports})
	}
	return out, nil
}

func appendConstraints(destination []policyConstraint, identities map[Identity]struct{}, ports []protocolPortConstraint, verdict Verdict) []policyConstraint {
	for identity := range identities {
		for _, portSpec := range ports {
			destination = append(destination, policyConstraint{
				identity: identity,
				protocol: portSpec.protocol,
				ports:    portSpec.ports,
				verdict:  verdict,
			})
		}
	}
	return destination
}

func cloneIPs(ips []net.IP) []net.IP {
	out := make([]net.IP, len(ips))
	for i, ip := range ips {
		out[i] = append(net.IP(nil), ip...)
	}
	return out
}
