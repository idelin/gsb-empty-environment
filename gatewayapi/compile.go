package gatewayapi

import (
	"fmt"
	"net/http"
	"sort"
	"strings"
	"time"
)

// Store is the desired-state snapshot consumed by the compiler.
type Store struct {
	GatewayClasses  []GatewayClass
	Gateways        []Gateway
	HTTPRoutes      []HTTPRoute
	ReferenceGrants []ReferenceGrant
	Namespaces      []Namespace
}

// Compiler compiles a Store into an immutable-adjacent CompiledState.
type Compiler struct {
	Store          Store
	ControllerName string
	Now            func() time.Time
}

// NewCompiler creates a compiler. ControllerName may be left empty to disable
// controller ownership filtering while still requiring GatewayClass existence.
func NewCompiler(store Store) *Compiler {
	return &Compiler{Store: store}
}

// Compile is the one-call convenience entry point.
func Compile(store Store) *CompiledState {
	return NewCompiler(store).Compile()
}

func (c *Compiler) now() time.Time {
	if c.Now != nil {
		return c.Now()
	}
	return time.Now()
}

// ListenerKey uniquely identifies a listener on a Gateway.
type ListenerKey struct {
	Gateway  NamespacedName
	Listener string
}

// String renders gateway/namespace/name/listener.
func (k ListenerKey) String() string {
	return k.Gateway.String() + "/" + k.Listener
}

// RouteBinding records one accepted route-to-listener attachment.
type RouteBinding struct {
	Route             NamespacedName
	ParentRefIndex    int
	Listener          ListenerKey
	HostIntersections []HostnameIntersectionResult
	Accepted          bool
}

// CompiledGatewayClass contains class validation conditions.
type CompiledGatewayClass struct {
	Class      GatewayClass
	Controlled bool
	Conditions []Condition
}

// CompiledListener contains the listener and accepted bindings.
type CompiledListener struct {
	Listener Listener
	Key      ListenerKey
	Bindings []RouteBinding
}

// CompiledGateway contains Gateway validation conditions and listeners.
type CompiledGateway struct {
	Gateway        Gateway
	ClassAvailable bool
	Conditions     []Condition
	Listeners      map[string]*CompiledListener
}

// ParentStatus is the status.parents[] entry for one ParentRef.
type ParentStatus struct {
	ParentRef      ParentRef
	ControllerName string
	Conditions     []Condition
	Bindings       []RouteBinding
}

// RouteStatus contains per-parent status entries.
type RouteStatus struct {
	Parents []ParentStatus
}

// CompiledRoute contains the route, generated status and resolved backends.
type CompiledRoute struct {
	Route               HTTPRoute
	Status              RouteStatus
	ResolvedRefs        Condition
	ResolvedRefsOK      bool
	ResolvedRefsMessage string
	Backends            map[int][]ResolvedBackend
}

// Candidate is one ordered match alternative bound to one listener.
type Candidate struct {
	ID             int
	Listener       ListenerKey
	Route          HTTPRoute
	ParentRefIndex int
	RuleIndex      int
	MatchIndex     int
	Match          HTTPRouteMatch
	Rule           RouteRule
	Backends       []ResolvedBackend
}

// Diagnostic describes a non-fatal compilation issue.
type Diagnostic struct {
	Severity string
	Resource string
	Type     string
	Reason   string
	Message  string
}

// CompiledState is the result of compiling a Store.
type CompiledState struct {
	GatewayClasses map[string]*CompiledGatewayClass
	Gateways       map[NamespacedName]*CompiledGateway
	Routes         map[NamespacedName]*CompiledRoute
	Grants         map[NamespacedName]ReferenceGrant
	Namespaces     map[string]Namespace
	Candidates     []*Candidate
	Diagnostics    []Diagnostic
}

// Compile builds indexes, evaluates attachments and authorization, and sorts
// candidates by the required precedence tuple.
func (c *Compiler) Compile() *CompiledState {
	now := c.now()
	state := &CompiledState{
		GatewayClasses: make(map[string]*CompiledGatewayClass),
		Gateways:       make(map[NamespacedName]*CompiledGateway),
		Routes:         make(map[NamespacedName]*CompiledRoute),
		Grants:         make(map[NamespacedName]ReferenceGrant),
		Namespaces:     make(map[string]Namespace),
	}

	for _, class := range c.Store.GatewayClasses {
		controlled := c.ControllerName == "" || class.Spec.ControllerName == c.ControllerName
		compiledClass := &CompiledGatewayClass{Class: class, Controlled: controlled}
		if controlled {
			compiledClass.Conditions = append(compiledClass.Conditions, NewCondition(
				ConditionAccepted, StatusTrue, ReasonAccepted,
				"GatewayClass accepted by controller", class.Generation, now,
			))
		} else {
			compiledClass.Conditions = append(compiledClass.Conditions, NewCondition(
				ConditionAccepted, StatusFalse, "ControllerNameMismatch",
				fmt.Sprintf("GatewayClass controller %q does not match compiler controller %q", class.Spec.ControllerName, c.ControllerName),
				class.Generation, now,
			))
		}
		state.GatewayClasses[class.Name] = compiledClass
	}

	for _, namespace := range c.Store.Namespaces {
		state.Namespaces[namespace.Name] = namespace
	}

	grantsByNamespace := make(map[string][]ReferenceGrant)
	for _, grant := range c.Store.ReferenceGrants {
		state.Grants[grant.Key()] = grant
		grantsByNamespace[grant.Namespace] = append(grantsByNamespace[grant.Namespace], grant)
	}

	for _, gateway := range c.Store.Gateways {
		state.Gateways[gateway.Key()] = c.compileGateway(gateway, state, now)
	}

	routes := append([]HTTPRoute(nil), c.Store.HTTPRoutes...)
	sort.Slice(routes, func(i, j int) bool {
		return routeCompileOrder(routes[i], routes[j]) < 0
	})

	for _, route := range routes {
		c.compileRoute(route, state, grantsByNamespace, now)
	}

	SortCandidates(state.Candidates)
	return state
}

// NewCondition creates a condition with the supplied transition time.
func NewCondition(conditionType string, status ConditionStatus, reason, message string, generation int64, now time.Time) Condition {
	return Condition{
		Type:               conditionType,
		Status:             status,
		Reason:             reason,
		Message:            message,
		ObservedGeneration: generation,
		LastTransitionTime: now,
	}
}

func routeCompileOrder(a, b HTTPRoute) int {
	if !a.CreatedAt.Equal(b.CreatedAt) {
		if a.CreatedAt.Before(b.CreatedAt) {
			return -1
		}
		return 1
	}
	return strings.Compare(a.Key().String(), b.Key().String())
}

func (c *Compiler) compileGateway(gateway Gateway, state *CompiledState, now time.Time) *CompiledGateway {
	compiled := &CompiledGateway{
		Gateway:   gateway,
		Listeners: make(map[string]*CompiledListener),
	}

	class, classFound := state.GatewayClasses[gateway.Spec.GatewayClassName]
	classAvailable := classFound && class.Controlled
	compiled.ClassAvailable = classAvailable

	switch {
	case !classFound:
		compiled.Conditions = append(compiled.Conditions, NewCondition(
			ConditionAccepted, StatusFalse, "GatewayClassNotFound",
			fmt.Sprintf("GatewayClass %q not found", gateway.Spec.GatewayClassName),
			gateway.Generation, now,
		))
		state.Diagnostics = append(state.Diagnostics, Diagnostic{
			Severity: "error", Resource: gateway.Key().String(), Type: "GatewayClass",
			Reason: "GatewayClassNotFound", Message: fmt.Sprintf("missing GatewayClass %q", gateway.Spec.GatewayClassName),
		})
	case !class.Controlled:
		compiled.Conditions = append(compiled.Conditions, NewCondition(
			ConditionAccepted, StatusFalse, "ControllerNameMismatch",
			fmt.Sprintf("GatewayClass %q is not controlled by %q", gateway.Spec.GatewayClassName, c.ControllerName),
			gateway.Generation, now,
		))
	default:
		compiled.Conditions = append(compiled.Conditions, NewCondition(
			ConditionAccepted, StatusTrue, ReasonAccepted,
			fmt.Sprintf("Gateway accepted using GatewayClass %q", gateway.Spec.GatewayClassName),
			gateway.Generation, now,
		))
	}

	seenListeners := make(map[string]bool)
	for _, listener := range gateway.Spec.Listeners {
		if seenListeners[listener.Name] {
			state.Diagnostics = append(state.Diagnostics, Diagnostic{
				Severity: "warning", Resource: gateway.Key().String(), Type: "Listener",
				Reason: "DuplicateListenerName", Message: fmt.Sprintf("duplicate listener name %q", listener.Name),
			})
		}
		seenListeners[listener.Name] = true
		compiled.Listeners[listener.Name] = &CompiledListener{
			Listener: listener,
			Key: ListenerKey{
				Gateway:  gateway.Key(),
				Listener: listener.Name,
			},
		}
	}

	return compiled
}

func (c *Compiler) compileRoute(route HTTPRoute, state *CompiledState, grantsByNamespace map[string][]ReferenceGrant, now time.Time) {
	compiledRoute := &CompiledRoute{
		Route:          route,
		ResolvedRefsOK: true,
		Backends:       make(map[int][]ResolvedBackend),
	}

	for ruleIndex, rule := range route.Spec.Rules {
		resolvedBackends := make([]ResolvedBackend, 0, len(rule.BackendRefs))
		for backendIndex, backendRef := range rule.BackendRefs {
			resolved := c.resolveBackend(route, ruleIndex, backendIndex, backendRef, grantsByNamespace)
			resolvedBackends = append(resolvedBackends, resolved)
			if !resolved.Allowed {
				compiledRoute.ResolvedRefsOK = false
				compiledRoute.ResolvedRefsMessage = resolved.Message
			}
		}
		compiledRoute.Backends[ruleIndex] = resolvedBackends
	}

	for parentIndex, parentRef := range route.Spec.ParentRefs {
		parentStatus := c.compileParent(route, parentIndex, parentRef, state, now)
		compiledRoute.Status.Parents = append(compiledRoute.Status.Parents, parentStatus)
	}

	if compiledRoute.ResolvedRefsOK {
		compiledRoute.ResolvedRefs = NewCondition(
			ConditionResolvedRefs, StatusTrue, ReasonResolvedRefs,
			"All backend references are resolved and authorized", route.Generation, now,
		)
	} else {
		message := compiledRoute.ResolvedRefsMessage
		if message == "" {
			message = "One or more backend references are not permitted"
		}
		compiledRoute.ResolvedRefs = NewCondition(
			ConditionResolvedRefs, StatusFalse, ReasonRefNotPermitted,
			message, route.Generation, now,
		)
	}

	for parentIndex := range compiledRoute.Status.Parents {
		compiledRoute.Status.Parents[parentIndex].Conditions = append(
			compiledRoute.Status.Parents[parentIndex].Conditions,
			compiledRoute.ResolvedRefs,
		)
	}

	for _, parentStatus := range compiledRoute.Status.Parents {
		for _, binding := range parentStatus.Bindings {
			for ruleIndex, rule := range route.Spec.Rules {
				matches := effectiveMatches(rule)
				for matchIndex, match := range matches {
					state.Candidates = append(state.Candidates, &Candidate{
						ID:             len(state.Candidates),
						Listener:       binding.Listener,
						Route:          route,
						ParentRefIndex: binding.ParentRefIndex,
						RuleIndex:      ruleIndex,
						MatchIndex:     matchIndex,
						Match:          match,
						Rule:           rule,
						Backends:       compiledRoute.Backends[ruleIndex],
					})
				}
			}
		}
	}

	state.Routes[route.Key()] = compiledRoute
}

type parentRejection struct {
	Reason  string
	Message string
}

func (c *Compiler) compileParent(route HTTPRoute, parentIndex int, parentRef ParentRef, state *CompiledState, now time.Time) ParentStatus {
	parentStatus := ParentStatus{
		ParentRef:      parentRef,
		ControllerName: c.ControllerName,
	}

	gatewayNamespace := parentRef.Namespace
	if gatewayNamespace == "" {
		gatewayNamespace = route.Namespace
	}
	gatewayKey := NamespacedName{Namespace: gatewayNamespace, Name: parentRef.Name}
	gateway, gatewayFound := state.Gateways[gatewayKey]

	if !parentKindSupported(parentRef) || !gatewayFound {
		parentStatus.Conditions = append(parentStatus.Conditions, NewCondition(
			ConditionAccepted, StatusFalse, ReasonNoMatchingParent,
			fmt.Sprintf("HTTPRoute %s cannot find Gateway %s", route.Key(), gatewayKey),
			route.Generation, now,
		))
		return parentStatus
	}

	if !gateway.ClassAvailable {
		parentStatus.Conditions = append(parentStatus.Conditions, NewCondition(
			ConditionAccepted, StatusFalse, ReasonNoMatchingParent,
			fmt.Sprintf("Gateway %s is not accepted because its GatewayClass is unavailable", gatewayKey),
			route.Generation, now,
		))
		return parentStatus
	}

	listenerNames := make([]string, 0, len(gateway.Listeners))
	for name := range gateway.Listeners {
		listenerNames = append(listenerNames, name)
	}
	sort.Strings(listenerNames)

	selectorMatches := 0
	var rejections []parentRejection
	var acceptedListenerNames []string

	for _, listenerName := range listenerNames {
		compiledListener := gateway.Listeners[listenerName]
		listener := compiledListener.Listener

		if parentRef.SectionName != "" && listener.Name != parentRef.SectionName {
			continue
		}
		if parentRef.Port != 0 && listener.Port != parentRef.Port {
			continue
		}
		selectorMatches++

		if !supportsHTTPRouteProtocol(listener.Protocol) {
			rejections = append(rejections, parentRejection{
				Reason:  ReasonUnsupportedProtocol,
				Message: fmt.Sprintf("listener %s protocol %q does not support HTTPRoute", listener.Name, listener.Protocol),
			})
			continue
		}

		if !listenerAllowsRoute(listener, gateway.Gateway.Namespace, route, state.Namespaces) {
			rejections = append(rejections, parentRejection{
				Reason:  ReasonNotAllowedByListeners,
				Message: fmt.Sprintf("listener %s allowedRoutes does not permit namespace %q", listener.Name, route.Namespace),
			})
			continue
		}

		if !listenerAllowsRouteKind(listener) {
			rejections = append(rejections, parentRejection{
				Reason:  ReasonNotAllowedByListeners,
				Message: fmt.Sprintf("listener %s allowedRoutes does not permit HTTPRoute", listener.Name),
			})
			continue
		}

		intersections := intersectRouteListenerHostnames(route.Spec.Hostnames, listener.Hostname)
		if len(intersections) == 0 {
			rejections = append(rejections, parentRejection{
				Reason:  ReasonNoMatchingListenerHostname,
				Message: fmt.Sprintf("route hostnames %v do not intersect listener %s hostname %q", route.Spec.Hostnames, listener.Name, listener.Hostname),
			})
			continue
		}

		binding := RouteBinding{
			Route:             route.Key(),
			ParentRefIndex:    parentIndex,
			Listener:          compiledListener.Key,
			HostIntersections: intersections,
			Accepted:          true,
		}
		compiledListener.Bindings = append(compiledListener.Bindings, binding)
		parentStatus.Bindings = append(parentStatus.Bindings, binding)
		acceptedListenerNames = append(acceptedListenerNames, listener.Name)
	}

	if len(parentStatus.Bindings) > 0 {
		parentStatus.Conditions = append(parentStatus.Conditions, NewCondition(
			ConditionAccepted, StatusTrue, ReasonAccepted,
			fmt.Sprintf("Route attached to Gateway %s listeners %v", gatewayKey, acceptedListenerNames),
			route.Generation, now,
		))
		return parentStatus
	}

	reason, message := summarizeParentRejection(parentRef, selectorMatches, rejections)
	parentStatus.Conditions = append(parentStatus.Conditions, NewCondition(
		ConditionAccepted, StatusFalse, reason, message, route.Generation, now,
	))
	return parentStatus
}

func parentKindSupported(ref ParentRef) bool {
	if ref.Group != "" && !strings.EqualFold(ref.Group, GroupName) {
		return false
	}
	if ref.Kind != "" && !strings.EqualFold(ref.Kind, KindGateway) {
		return false
	}
	return true
}

func summarizeParentRejection(ref ParentRef, selectorMatches int, rejections []parentRejection) (string, string) {
	if selectorMatches == 0 {
		switch {
		case ref.SectionName != "" && ref.Port != 0:
			return ReasonNoMatchingParent, fmt.Sprintf("no listener matches sectionName %q and port %d", ref.SectionName, ref.Port)
		case ref.SectionName != "":
			return ReasonNoMatchingParent, fmt.Sprintf("no listener matches sectionName %q", ref.SectionName)
		case ref.Port != 0:
			return ReasonNoMatchingParent, fmt.Sprintf("no listener matches port %d", ref.Port)
		default:
			return ReasonNoMatchingParent, "Gateway has no listeners"
		}
	}

	priority := map[string]int{
		ReasonUnsupportedProtocol:        1,
		ReasonNotAllowedByListeners:      2,
		ReasonNoMatchingListenerHostname: 3,
	}
	chosen := rejections[0]
	for _, rejection := range rejections[1:] {
		if priority[rejection.Reason] < priority[chosen.Reason] {
			chosen = rejection
		}
	}
	messages := make([]string, 0, len(rejections))
	for _, rejection := range rejections {
		messages = append(messages, rejection.Message)
	}
	return chosen.Reason, fmt.Sprintf("%s; all candidate listeners rejected: %v", chosen.Message, messages)
}

func supportsHTTPRouteProtocol(protocol string) bool {
	switch normalizeProtocol(protocol) {
	case ProtocolHTTP, ProtocolHTTPS:
		return true
	default:
		return false
	}
}

func normalizeProtocol(protocol string) string {
	switch {
	case strings.EqualFold(protocol, ProtocolHTTP), strings.EqualFold(protocol, "HTTP/1.0"), strings.EqualFold(protocol, "HTTP/1.1"), strings.EqualFold(protocol, "HTTP/2"):
		return ProtocolHTTP
	case strings.EqualFold(protocol, ProtocolHTTPS), strings.EqualFold(protocol, "TLS"), strings.EqualFold(protocol, "HTTPS/1.1"):
		return ProtocolHTTPS
	default:
		return protocol
	}
}

func listenerAllowsRoute(listener Listener, gatewayNamespace string, route HTTPRoute, namespaces map[string]Namespace) bool {
	from := NamespaceSame
	var selector LabelSelector
	if listener.AllowedRoutes != nil && listener.AllowedRoutes.Namespaces != nil {
		if listener.AllowedRoutes.Namespaces.From != "" {
			from = listener.AllowedRoutes.Namespaces.From
		}
		selector = listener.AllowedRoutes.Namespaces.Selector
	}

	switch from {
	case NamespaceAll:
		return true
	case NamespaceSelector:
		labels := map[string]string{}
		if namespace, ok := namespaces[route.Namespace]; ok {
			labels = namespace.Labels
		}
		return SelectorMatches(selector, labels)
	default:
		return route.Namespace == gatewayNamespace
	}
}

func listenerAllowsRouteKind(listener Listener) bool {
	if listener.AllowedRoutes == nil || len(listener.AllowedRoutes.Kinds) == 0 {
		return true
	}
	for _, allowedKind := range listener.AllowedRoutes.Kinds {
		group := allowedKind.Group
		if group == "" {
			group = GroupName
		}
		if strings.EqualFold(group, GroupName) && strings.EqualFold(allowedKind.Kind, KindHTTPRoute) {
			return true
		}
	}
	return false
}

// SelectorMatches evaluates MatchLabels and MatchExpressions with AND semantics.
func SelectorMatches(selector LabelSelector, labels map[string]string) bool {
	for key, expected := range selector.MatchLabels {
		if labels[key] != expected {
			return false
		}
	}
	for _, requirement := range selector.MatchExpressions {
		if !requirementMatches(requirement, labels) {
			return false
		}
	}
	return true
}

func requirementMatches(requirement LabelSelectorRequirement, labels map[string]string) bool {
	value, exists := labels[requirement.Key]
	switch requirement.Operator {
	case "In":
		if !exists {
			return false
		}
		for _, allowed := range requirement.Values {
			if value == allowed {
				return true
			}
		}
		return false
	case "NotIn":
		if !exists {
			return true
		}
		for _, excluded := range requirement.Values {
			if value == excluded {
				return false
			}
		}
		return true
	case "Exists":
		return exists
	case "DoesNotExist":
		return !exists
	default:
		return false
	}
}

func (c *Compiler) resolveBackend(
	route HTTPRoute,
	ruleIndex int,
	backendIndex int,
	ref BackendRef,
	grantsByNamespace map[string][]ReferenceGrant,
) ResolvedBackend {
	group := ref.Group
	kind := ref.Kind
	if kind == "" {
		kind = KindService
	}
	targetNamespace := ref.Namespace
	if targetNamespace == "" {
		targetNamespace = route.Namespace
	}

	weight := 1
	if ref.Weight != nil {
		weight = *ref.Weight
	}
	if weight < 0 {
		weight = 0
	}

	resolved := ResolvedBackend{
		Ref:               ref,
		Target:            NamespacedName{Namespace: targetNamespace, Name: ref.Name},
		Group:             group,
		Kind:              kind,
		Weight:            weight,
		RequestedWeight:   ref.Weight,
		Allowed:           true,
		PlaceholderStatus: 0,
	}

	if ref.Name == "" {
		resolved.Allowed = false
		resolved.PlaceholderStatus = http.StatusInternalServerError
		resolved.AuthorizationReason = ReasonBackendNotFound
		resolved.Message = fmt.Sprintf("HTTPRoute %s rule %d backend %d has an empty name", route.Key(), ruleIndex, backendIndex)
		return resolved
	}

	if targetNamespace == route.Namespace {
		return resolved
	}

	grant, allowed := FindReferenceGrant(
		grantsByNamespace[targetNamespace],
		targetNamespace,
		route.Namespace,
		GroupName,
		KindHTTPRoute,
		group,
		kind,
		ref.Name,
	)
	if !allowed {
		resolved.Allowed = false
		resolved.PlaceholderStatus = http.StatusInternalServerError
		resolved.AuthorizationReason = ReasonRefNotPermitted
		resolved.Message = fmt.Sprintf(
			"HTTPRoute %s in namespace %s is not authorized by a ReferenceGrant in namespace %s to reference %s/%s/%s",
			route.Name, route.Namespace, targetNamespace, displayGroup(group), kind, ref.Name,
		)
		return resolved
	}

	resolved.GrantKey = grant.Key()
	return resolved
}

func displayGroup(group string) string {
	if group == "" {
		return CoreGroup
	}
	return group
}
